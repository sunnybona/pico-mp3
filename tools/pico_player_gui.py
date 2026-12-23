# -*- coding: utf-8 -*-
"""
sd_player 串口控制台  ——  RP2040 MP3/WAV 播放器测试界面

对端固件: pico-mp3/examples/sd_player.c (v12+)
  按键: n 下一首 / p 暂停 / r 重播 / l 列曲目 / b 进 BOOTSEL
  心跳: [1/5] 01_44k_st.mp3  loop=0 pos=54126/2134560 44kHz mp3 t=10895ms(+2925)

用法: 双击 启动测试界面.bat，或 python pico_player_gui.py
依赖: pyserial (tkinter 为 Python 自带)
"""

import os
import re
import sys
import time
import queue
import threading
import traceback
import tkinter as tk
from tkinter import ttk, messagebox, filedialog

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    serial = None
    list_ports = None

APP = "sd_player 控制台"
VER = "1.0"
BAUD = 115200

# ---------- 配色 ----------
BG      = "#14161a"
CARD    = "#1d2026"
CARD2   = "#252a32"
FG      = "#e6e9ef"
DIM     = "#8b94a3"
ACCENT  = "#4ea1ff"
OK      = "#3ddc84"
WARN    = "#ffb300"
BAD     = "#ff5252"

# ---------- 正则 ----------
RE_HB = re.compile(
    r"^\[(\d+)/(\d+)\]\s+(.*?)\s+loop=(\d+)\s+pos=(\d+)/(\d+)\s+(\d+)kHz\s*(mp3|wav)?\s*"
    r"(?:vol=(\d+)%)?\s*t=(\d+)ms\(\+(\d+)\)"
)
RE_VOL = re.compile(r"^vol=(\d+)%(\s+\(muted\))?")
RE_OPEN = re.compile(r"^\[(\d+)/(\d+)\]\s+(.*?)\s+\((\d+) B\)$")
RE_MP3 = re.compile(r"^mp3:\s+(\d+) Hz,\s+(\d+) kbps,\s+(\d+) ch")
RE_WAV = re.compile(r"^wav:\s+(\d+) Hz,\s+(\d+) ch,\s+16 bit,\s+data (\d+) B,\s+(\d+) ms")
RE_LISTH = re.compile(r"^----\s+(\d+) track\(s\)\s+----")
RE_LISTI = re.compile(r"^\s+\[(\d+)\](\*?)\s+(.+)$")
RE_I2S = re.compile(r"^i2s running at (\d+) Hz")
RE_RATE = re.compile(r"^rate change (\d+) -> (\d+) Hz")
RE_PAUSE = re.compile(r"^paused=(\d)")
RE_BOOT = re.compile(r"^boot#(\d+) wdt_reason=(-?\d+)")
RE_ERR = re.compile(r"^(f_mount failed|no mp3 frame|wav unsupported|f_open\()")


class State:
    def __init__(self):
        self.port = None
        self.connected = False
        self.track_idx = 0
        self.track_n = 0
        self.track_name = ""
        self.fmt = ""
        self.rate = 0
        self.size = 0
        self.pos = 0
        self.loops = 0
        self.delta = 0
        self.t_boot = 0
        self.kbps = 0
        self.ch = 0
        self.dur_s = 0.0
        self.paused = False
        self.vol = 100
        self.muted = False
        self.tracks = []
        self.deltas = []          # 最近心跳间隔，用于稳定度曲线
        self.last_hb_wall = 0.0
        self.boot_fail = 0
        self.wdt_reason = 0
        self.rate_changed = 0


def fmt_time(s):
    if s is None or s < 0 or s != s:
        return "--:--"
    s = int(s)
    return "%d:%02d" % (s // 60, s % 60)


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("%s v%s  ·  RP2040 播放器" % (APP, VER))
        self.geometry("1040x720")
        self.minsize(900, 660)
        self.configure(bg=BG)

        self.st = State()
        self.q = queue.Queue()
        self.ser = None
        self.reader = None
        self.stop_flag = threading.Event()
        self.logfile = None
        self.trace = None
        self._vol_job = None
        self._vol_sent = 0.0
        self._vol_echo = False

        self._style()
        self._build()
        self._refresh_ports()
        self.after(400, self._auto_connect)
        self.after(60, self._pump)
        self.after(500, self._tick)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    # ================= 样式 =================
    def _style(self):
        s = ttk.Style(self)
        try:
            s.theme_use("clam")
        except Exception:
            pass
        s.configure(".", background=BG, foreground=FG, font=("Microsoft YaHei UI", 9))
        s.configure("TFrame", background=BG)
        s.configure("Card.TFrame", background=CARD, relief="flat")
        s.configure("TLabel", background=BG, foreground=FG)
        s.configure("Card.TLabel", background=CARD, foreground=FG)
        s.configure("Dim.TLabel", background=CARD, foreground=DIM, font=("Microsoft YaHei UI", 8))
        s.configure("Big.TLabel", background=CARD, foreground=FG,
                    font=("Microsoft YaHei UI", 15, "bold"))
        s.configure("Mono.TLabel", background=CARD, foreground=FG, font=("Consolas", 10))
        s.configure("TButton", background=CARD2, foreground=FG, borderwidth=0,
                    focuscolor=CARD2, padding=(10, 7), font=("Microsoft YaHei UI", 9))
        s.map("TButton",
              background=[("active", "#323844"), ("pressed", "#3d4552"), ("disabled", CARD)],
              foreground=[("disabled", "#5a6270")])
        s.configure("Go.TButton", background=ACCENT, foreground="#08111d",
                    font=("Microsoft YaHei UI", 9, "bold"))
        s.map("Go.TButton", background=[("active", "#6fb4ff"), ("pressed", "#2f86e0")])
        s.configure("Danger.TButton", background="#4a2226", foreground="#ff9a9a")
        s.map("Danger.TButton", background=[("active", "#5f2b30")])
        s.configure("TCombobox", fieldbackground=CARD2, background=CARD2, foreground=FG,
                    arrowcolor=FG, borderwidth=0)
        s.configure("Horizontal.TProgressbar", background=ACCENT, troughcolor="#2a2f38",
                    borderwidth=0, thickness=14)

    # ================= 布局 =================
    def _build(self):
        pad = dict(padx=10, pady=6)

        top = ttk.Frame(self)
        top.pack(fill="x", **pad)

        ttk.Label(top, text="端口").pack(side="left")
        self.cb_port = ttk.Combobox(top, width=26, state="readonly")
        self.cb_port.pack(side="left", padx=(6, 4))
        ttk.Button(top, text="刷新", command=self._refresh_ports).pack(side="left")
        self.btn_conn = ttk.Button(top, text="连接", style="Go.TButton", command=self._toggle_conn)
        self.btn_conn.pack(side="left", padx=8)

        self.lamp = tk.Canvas(top, width=14, height=14, bg=BG, highlightthickness=0)
        self.lamp.pack(side="left", padx=(6, 4))
        self.dot = self.lamp.create_oval(2, 2, 12, 12, fill="#555", outline="")
        self.lb_conn = ttk.Label(top, text="未连接", foreground=DIM)
        self.lb_conn.pack(side="left")

        self.var_recon = tk.BooleanVar(value=True)
        ttk.Checkbutton(top, text="断开后自动重连", variable=self.var_recon).pack(side="right")

        # ---- 主卡片：当前曲目 ----
        card = ttk.Frame(self, style="Card.TFrame")
        card.pack(fill="x", padx=10, pady=(4, 6))
        inner = ttk.Frame(card, style="Card.TFrame")
        inner.pack(fill="x", padx=14, pady=12)

        self.lb_track = ttk.Label(inner, text="—  等待连接  —", style="Big.TLabel")
        self.lb_track.pack(anchor="w")

        self.lb_sub = ttk.Label(inner, text="插入板子后点「连接」，固件上电即自动开播",
                                style="Dim.TLabel")
        self.lb_sub.pack(anchor="w", pady=(2, 10))

        self.pb = ttk.Progressbar(inner, style="Horizontal.TProgressbar",
                                  maximum=1000, value=0)
        self.pb.pack(fill="x")

        row = ttk.Frame(inner, style="Card.TFrame")
        row.pack(fill="x", pady=(6, 0))
        self.lb_pos = ttk.Label(row, text="0:00 / --:--", style="Mono.TLabel")
        self.lb_pos.pack(side="left")
        self.lb_meta = ttk.Label(row, text="", style="Mono.TLabel", foreground=DIM)
        self.lb_meta.pack(side="right")

        # ---- 按钮条 ----
        bar = ttk.Frame(self)
        bar.pack(fill="x", padx=10)
        self.btn_replay = ttk.Button(bar, text="⟲  重播  (R)", command=lambda: self.cmd("r"))
        self.btn_replay.pack(side="left", padx=(0, 6))
        self.btn_pause = ttk.Button(bar, text="❚❚  暂停  (空格)", command=lambda: self.cmd("p"))
        self.btn_pause.pack(side="left", padx=6)
        self.btn_next = ttk.Button(bar, text="▶▶  下一首  (→)", command=lambda: self.cmd("n"))
        self.btn_next.pack(side="left", padx=6)
        ttk.Button(bar, text="☰  列曲目  (L)", command=lambda: self.cmd("l")).pack(side="left", padx=6)
        ttk.Button(bar, text="⤓  保存日志", command=self._save_log).pack(side="right")
        ttk.Button(bar, text="⚡ BOOTSEL  (B)", style="Danger.TButton",
                   command=self._bootsel).pack(side="right", padx=6)

        # ---- 音量 ----
        vcard = ttk.Frame(self, style="Card.TFrame")
        vcard.pack(fill="x", padx=10, pady=(8, 0))
        vin = ttk.Frame(vcard, style="Card.TFrame")
        vin.pack(fill="x", padx=14, pady=9)
        ttk.Label(vin, text="音量", style="Card.TLabel").pack(side="left", padx=(0, 8))
        self.vol_var = tk.IntVar(value=100)
        self.sc_vol = tk.Scale(vin, from_=0, to=150, orient="horizontal",
                               variable=self.vol_var, showvalue=0, resolution=5,
                               command=self._on_vol_move, bg=CARD, fg=FG,
                               troughcolor="#2c323c", highlightthickness=0, bd=0,
                               sliderrelief="flat", activebackground=ACCENT,
                               length=380, sliderlength=20, width=11)
        self.sc_vol.pack(side="left", fill="x", expand=True, padx=(0, 10))
        self.lb_vol = ttk.Label(vin, text="100%", style="Mono.TLabel", width=7, anchor="e")
        self.lb_vol.pack(side="left")
        self.btn_mute = ttk.Button(vin, text="静音 (M)", command=self._toggle_mute)
        self.btn_mute.pack(side="left", padx=(10, 0))
        ttk.Button(vin, text="+", width=3,
                   command=lambda: self._step_vol(5)).pack(side="left", padx=(6, 0))
        ttk.Button(vin, text="−", width=3,
                   command=lambda: self._step_vol(-5)).pack(side="left", padx=4)

        # ---- 中部：曲目表 + 实时指标 ----
        mid = ttk.Frame(self)
        mid.pack(fill="both", expand=False, padx=10, pady=(8, 0))

        left = ttk.Frame(mid, style="Card.TFrame")
        left.pack(side="left", fill="both", expand=True)
        ttk.Label(left, text="曲目列表（点击后连发 n 跳转）", style="Dim.TLabel").pack(
            anchor="w", padx=10, pady=(8, 2))
        self.lb_tracks = tk.Listbox(left, bg=CARD, fg=FG, selectbackground=ACCENT,
                                    selectforeground="#08111d", borderwidth=0,
                                    highlightthickness=0, activestyle="none",
                                    font=("Consolas", 10), height=6)
        self.lb_tracks.pack(fill="both", expand=True, padx=10, pady=(0, 10))
        self.lb_tracks.bind("<Double-Button-1>", self._jump_track)

        right = ttk.Frame(mid, style="Card.TFrame", width=330)
        right.pack(side="left", fill="y", padx=(8, 0))
        right.pack_propagate(False)
        ttk.Label(right, text="实时指标", style="Dim.TLabel").pack(anchor="w", padx=12, pady=(8, 4))
        self.grid_stats = {}
        for i, k in enumerate(["格式", "采样率", "码率/声道", "心跳间隔", "音量", "已循环", "启动失败"]):
            ttk.Label(right, text=k, style="Dim.TLabel").grid(row=i, column=0, sticky="w",
                                                              padx=(12, 6), pady=2)
            v = ttk.Label(right, text="—", style="Mono.TLabel")
            v.grid(row=i, column=1, sticky="e", padx=(0, 12), pady=2)
            self.grid_stats[k] = v
        right.grid_columnconfigure(1, weight=1)

        # 稳定度曲线
        ttk.Label(right, text="缓冲节拍稳定度（应贴住虚线）", style="Dim.TLabel").pack(
            anchor="w", padx=12, pady=(10, 2))
        self.cv = tk.Canvas(right, height=88, bg="#101318", highlightthickness=0)
        self.cv.pack(fill="x", padx=12, pady=(0, 10))

        # ---- 日志 ----
        low = ttk.Frame(self)
        low.pack(fill="both", expand=True, padx=10, pady=(8, 10))

        lh = ttk.Frame(low)
        lh.pack(fill="x")
        ttk.Label(lh, text="串口原始日志", foreground=DIM).pack(side="left")
        self.var_autoscroll = tk.BooleanVar(value=True)
        ttk.Checkbutton(lh, text="自动滚动", variable=self.var_autoscroll).pack(side="right")
        self.var_showhb = tk.BooleanVar(value=False)
        ttk.Checkbutton(lh, text="显示心跳行", variable=self.var_showhb).pack(side="right", padx=8)

        wrap = ttk.Frame(low)
        wrap.pack(fill="both", expand=True, pady=(4, 0))
        self.txt = tk.Text(wrap, bg="#0c0e12", fg="#cfd6e0", insertbackground=FG,
                           borderwidth=0, highlightthickness=0, wrap="none",
                           font=("Consolas", 9), height=12)
        sb = ttk.Scrollbar(wrap, command=self.txt.yview)
        self.txt.configure(yscrollcommand=sb.set)
        self.txt.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")
        self.txt.tag_configure("err", foreground=BAD)
        self.txt.tag_configure("ok", foreground=OK)
        self.txt.tag_configure("warn", foreground=WARN)
        self.txt.tag_configure("hb", foreground="#5b6472")
        self.txt.tag_configure("sys", foreground=ACCENT)

        # 自定义命令
        cbar = ttk.Frame(self)
        cbar.pack(fill="x", padx=10, pady=(0, 10))
        ttk.Label(cbar, text="自定义发送", foreground=DIM).pack(side="left")
        self.ent = ttk.Entry(cbar)
        self.ent.pack(side="left", fill="x", expand=True, padx=8)
        self.ent.bind("<Return>", lambda e: self._send_entry())
        ttk.Button(cbar, text="发送", command=self._send_entry).pack(side="left")

        self.bind_all("<KeyPress>", self._hotkey)

    def _hotkey(self, ev):
        w = self.focus_get()
        if isinstance(w, (ttk.Entry, tk.Entry)):      # 正在输入框里打字，不抢键
            return
        k = ev.keysym
        if k == "space":
            self.cmd("p")
        elif k == "Right":
            self.cmd("n")
        elif k in ("r", "R"):
            self.cmd("r")
        elif k in ("l", "L"):
            self.cmd("l")
        elif k in ("b", "B"):
            self._bootsel()
        elif k in ("m", "M"):
            self._toggle_mute()
        elif k == "Up":
            self._step_vol(5)
        elif k == "Down":
            self._step_vol(-5)

    # ================= 串口 =================
    def _refresh_ports(self):
        cur = self.cb_port.get()
        items = []
        if list_ports:
            for p in sorted(list_ports.comports()):
                items.append("%s  %s" % (p.device, (p.description or "")[:34]))
        self.cb_port["values"] = items
        for it in items:
            if it.startswith("COM4"):
                self.cb_port.set(it)
                break
        else:
            if items:
                self.cb_port.set(items[0])
            elif cur:
                self.cb_port.set(cur)

    # ================= 音量 =================
    def _on_vol_move(self, v):
        v = int(float(v))
        self.lb_vol.configure(text="%d%%" % v)
        if self._vol_echo:                    # 是设备回报引起的移动，别回发
            return
        self.st.vol = v
        self._vol_sent = time.time()
        if self._vol_job:
            self.after_cancel(self._vol_job)
        self._vol_job = self.after(140, lambda: self._send_vol(v))

    def _send_vol(self, v):
        self._vol_job = None
        self._vol_sent = time.time()
        self.st.vol = v
        self.st.muted = (v == 0)
        self.cmd("v%03d" % max(0, min(150, v)))

    def _step_vol(self, d):
        v = max(0, min(150, int(self.vol_var.get()) + d))
        self.vol_var.set(v)                   # 会触发 _on_vol_move
        self._on_vol_move(v)

    def _sync_vol(self, value, force=False):
        """固件回报的音量，写回滑块；自己刚发出去的 1.2s 内不回弹"""
        self.st.vol = value
        self.st.muted = (value == 0)
        if not force and time.time() - self._vol_sent < 1.2:
            return
        self._vol_echo = True
        try:
            self.vol_var.set(value)
            self.lb_vol.configure(text="%d%%" % value)
        finally:
            self._vol_echo = False

    def _toggle_mute(self):
        self.cmd("m")
        self.st.muted = not self.st.muted
        self.btn_mute.configure(text=("取消静音" if self.st.muted else "静音 (M)"))
        self._update_card()

    def _auto_connect(self):
        """开机只有一个串口就直接连，省一次点击"""
        items = self.cb_port["values"] or ()
        if len(items) == 1 and not self.st.connected:
            self._log("[界面] 检测到唯一串口 %s，自动连接" % items[0].split()[0], "sys")
            self._connect()

    def _toggle_conn(self):
        if self.st.connected:
            self._disconnect("手动断开")
        else:
            self._connect()

    def _connect(self):
        if serial is None:
            messagebox.showerror(APP, "缺少 pyserial，请先: pip install pyserial")
            return
        sel = self.cb_port.get().strip()
        if not sel:
            messagebox.showwarning(APP, "没有可用串口，插好板子后点「刷新」")
            return
        port = sel.split()[0]
        try:
            self.ser = serial.Serial(port, BAUD, timeout=0.15,
                                     dsrdtr=False, rtscts=False)
            try:
                self.ser.dtr = True
                self.ser.rts = True
            except Exception:
                pass
        except Exception as e:
            self.lb_conn.configure(text="打不开 %s" % port, foreground=BAD)
            self.lamp.itemconfigure(self.dot, fill=BAD)
            self._log("[界面] 打开 %s 失败: %s" % (port, e), "err")
            return

        self.st.connected = True
        self.st.port = port
        self.stop_flag.clear()
        self.reader = threading.Thread(target=self._reader_loop, daemon=True)
        self.reader.start()
        self.lamp.itemconfigure(self.dot, fill=OK)
        self.lb_conn.configure(text="已连接 %s @%d" % (port, BAUD), foreground=OK)
        self.btn_conn.configure(text="断开")
        self._log("[界面] 已连接 %s，DTR/RTS 置高" % port, "sys")
        self.focus_force()

    def _disconnect(self, why=""):
        self.st.connected = False
        self.stop_flag.set()
        try:
            if self.ser:
                self.ser.close()
        except Exception:
            pass
        self.ser = None
        self.lamp.itemconfigure(self.dot, fill="#555")
        self.lb_conn.configure(text="未连接", foreground=DIM)
        self.btn_conn.configure(text="连接")
        if why:
            self._log("[界面] 断开：%s" % why, "warn")

    def _reader_loop(self):
        buf = ""
        while not self.stop_flag.is_set():
            try:
                data = self.ser.read(4096)
            except Exception as e:
                if not self.stop_flag.is_set():
                    self.q.put(("__error__", str(e)))
                return
            if not data:
                continue
            buf += data.decode("utf-8", "replace")
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                self.q.put(("__line__", line.rstrip("\r")))
        return

    def cmd(self, ch):
        if not self.st.connected or not self.ser:
            self._log("[界面] 未连接，忽略命令 '%s'" % ch, "warn")
            return
        try:
            self.ser.write(ch.encode())
            self.ser.flush()
            if self.logfile:
                self.logfile.write("\n>> %s\n" % ch)
                self.logfile.flush()
        except Exception as e:
            self._log("[界面] 发送失败: %s" % e, "err")

    def _send_entry(self):
        t = self.ent.get()
        if not t:
            return
        if not self.st.connected or not self.ser:
            self._log("[界面] 未连接", "warn")
            return
        try:
            self.ser.write(t.encode("utf-8", "replace"))
            self.ser.flush()
            self._log("[界面] → %r" % t, "sys")
        except Exception as e:
            self._log("[界面] 发送失败: %s" % e, "err")
        self.ent.delete(0, "end")

    def _bootsel(self):
        if messagebox.askyesno(APP, "发送 b 让板子重启进 BOOTSEL？\n（播放会中断，之后需要重新烧写或断电上电）"):
            self.cmd("b")

    # ================= 日志 =================
    def _log(self, line, kind=""):
        if self.logfile:
            try:
                self.logfile.write(line + "\n")
            except Exception:
                pass
        if self.trace:
            try:
                with open(self.trace, "a", encoding="utf-8") as f:
                    f.write(line + "\n")
            except Exception:
                pass
        if kind == "hb" and not self.var_showhb.get():
            return
        self.txt.insert("end", line + "\n", kind)
        if int(self.txt.index("end-1c").split(".")[0]) > 3000:
            self.txt.delete("1.0", "600.0")
        if self.var_autoscroll.get():
            self.txt.see("end")

    def _save_log(self):
        path = filedialog.asksaveasfilename(
            defaultextension=".txt", initialfile="player_%s.log" % time.strftime("%H%M%S"),
            filetypes=[("文本日志", "*.txt"), ("全部", "*.*")])
        if not path:
            return
        try:
            with open(path, "w", encoding="utf-8") as f:
                f.write(self.txt.get("1.0", "end"))
            self._log("[界面] 日志已保存: %s" % path, "ok")
        except Exception as e:
            self._log("[界面] 保存失败: %s" % e, "err")

    # ================= 事件泵 =================
    def _pump(self):
        try:
            for _ in range(400):
                kind, payload = self.q.get_nowait()
                if kind == "__error__":
                    self._log("[界面] 串口读错误: %s" % payload, "err")
                    self._disconnect("读错误")
                    if self.var_recon.get():
                        self.after(1200, self._reconnect_try)
                else:
                    self._on_line(payload)
        except queue.Empty:
            pass
        self.after(60, self._pump)

    def _reconnect_try(self):
        if not self.st.connected:
            self._refresh_ports()
            self._connect()

    def _on_line(self, line):
        st = self.st
        if not line.strip():
            return

        kind = ""
        if line.startswith("["):
            m = RE_HB.match(line)
            if m:
                kind = "hb"
                (idx, tot, name, loops, pos, size,
                 khz, fmt, vol, t_ms, dv) = m.groups()
                st.track_idx, st.track_n = int(idx), int(tot)
                st.track_name, st.loops = name, int(loops)
                st.pos, st.size = int(pos), int(size)
                st.rate = int(khz) * 1000
                if fmt:
                    st.fmt = fmt
                if vol is not None:
                    self._sync_vol(int(vol))
                st.t_boot, st.delta = int(t_ms), int(dv)
                st.last_hb_wall = time.time()
                st.deltas.append(int(dv))
                if len(st.deltas) > 120:
                    st.deltas.pop(0)
                self._draw_curve()
                self._update_card()
            else:
                m = RE_OPEN.match(line)
                if m:
                    idx, tot, name, size = m.groups()
                    st.track_idx, st.track_n = int(idx), int(tot)
                    st.track_name, st.size = name, int(size)
                    st.pos, st.loops = 0, 0
                    st.kbps = st.ch = 0
                    st.dur_s = 0.0
                    st.deltas = []
                    st.last_hb_wall = time.time()
                    self._update_card()
                    self._draw_curve()

        if not kind:
            m = RE_MP3.match(line)
            if m:
                st.rate, st.kbps, st.ch = int(m.group(1)), int(m.group(2)), int(m.group(3))
                st.fmt = "mp3"
                if st.kbps and st.size:
                    st.dur_s = st.size * 8.0 / (st.kbps * 1000.0)
                self._update_card()
            m = RE_WAV.match(line)
            if m:
                st.rate, st.ch = int(m.group(1)), int(m.group(2))
                st.kbps, st.fmt = 0, "wav"
                st.dur_s = int(m.group(4)) / 1000.0
                self._update_card()
            m = RE_LISTH.match(line)
            if m:
                st.tracks = []
                self.lb_tracks.delete(0, "end")
            m = RE_LISTI.match(line)
            if m:
                i, cur, name = int(m.group(1)), m.group(2), m.group(3)
                while len(st.tracks) <= i:
                    st.tracks.append("")
                st.tracks[i] = name
                self.lb_tracks.insert(i, ("%s %s" % ("▶" if cur else " ", name)))
            m = RE_I2S.match(line)
            if m:
                st.rate = int(m.group(1))
                kind = "ok"
            m = RE_RATE.match(line)
            if m:
                st.rate = int(m.group(2))
                st.rate_changed += 1
                kind = "warn"
            m = RE_PAUSE.match(line)
            if m:
                st.paused = bool(int(m.group(1)))
                self.btn_pause.configure(text=("▶  继续  (空格)" if st.paused else "❚❚  暂停  (空格)"))
                kind = "warn" if st.paused else "ok"
            m = RE_VOL.match(line)
            if m:
                self._sync_vol(int(m.group(1)), force=True)
                kind = "warn" if m.group(2) else "ok"
            m = RE_BOOT.match(line)
            if m:
                st.boot_fail, st.wdt_reason = int(m.group(1)), int(m.group(2))
                kind = "err" if st.boot_fail else "sys"
            if RE_ERR.search(line):
                kind = "err"

        self._log(line, kind)

    # ================= 刷新界面 =================
    def _update_card(self):
        st = self.st
        if st.track_name:
            self.lb_track.configure(
                text="%s   %s" % ("[%d/%d]" % (st.track_idx, st.track_n) if st.track_n else "",
                                  st.track_name))
            bits = []
            if st.fmt:
                bits.append(st.fmt.upper())
            if st.rate:
                bits.append("%.2f kHz" % (st.rate / 1000.0))
            if st.kbps:
                bits.append("%d kbps" % st.kbps)
            if st.ch:
                bits.append("立体声" if st.ch > 1 else "单声道")
            if st.size:
                bits.append("%.2f MB" % (st.size / 1048576.0))
            if st.paused:
                bits.append("｜已暂停")
            self.lb_sub.configure(text="  ·  ".join(bits))
        if st.size:
            self.pb.configure(value=1000.0 * min(1.0, st.pos / float(st.size)))
        if st.dur_s:
            played = st.dur_s * (st.pos / float(st.size) if st.size else 0)
            self.lb_pos.configure(text="%s / %s" % (fmt_time(played), fmt_time(st.dur_s)))
        elif st.size:
            self.lb_pos.configure(text="%d%%" % int(100.0 * st.pos / st.size))
        self.lb_meta.configure(text="pos=%d/%d  loop=%d  t=%.1fs"
                               % (st.pos, st.size, st.loops, st.t_boot / 1000.0))

        s = self.grid_stats
        s["格式"].configure(text=(st.fmt.upper() or "—"))
        s["采样率"].configure(text=("%.2f kHz" % (st.rate / 1000.0)) if st.rate else "—")
        s["码率/声道"].configure(text=("%d kbps / %dch" % (st.kbps, st.ch)) if st.kbps
                                 else ("16bit / %dch" % st.ch if st.ch else "—"))
        if st.delta:
            exp = 512 * 256 * 1000.0 / st.rate if st.rate else 0
            txt = "%d ms" % st.delta
            if exp:
                err = (st.delta - exp) / exp * 100.0
                txt += "  (%+.1f%%)" % err
                s["心跳间隔"].configure(foreground=(OK if abs(err) < 3 else WARN))
            s["心跳间隔"].configure(text=txt)
        s["音量"].configure(text=("%d%%" % st.vol) + (" · 静音" if st.muted else ""),
                            foreground=(WARN if st.muted else FG))
        s["已循环"].configure(text=str(st.loops))
        s["启动失败"].configure(
            text=("%d 次" % st.boot_fail) if st.boot_fail else "0 次",
            foreground=(BAD if st.boot_fail >= 2 else (WARN if st.boot_fail else DIM)))

    def _draw_curve(self):
        c = self.cv
        c.delete("all")
        w, h = c.winfo_width() or 300, int(c["height"])
        if w < 20:
            return
        c.create_rectangle(0, 0, w, h - 1, fill="#101318", outline="#222831")
        st = self.st
        exp = 512 * 256 * 1000.0 / st.rate if st.rate else 0
        if not exp or not st.deltas:
            c.create_text(w // 2, h // 2, text="等待心跳…", fill="#4a525f",
                          font=("Microsoft YaHei UI", 8))
            return
        lo, hi = exp * 0.9, exp * 1.1
        def y_of(v):
            v = max(lo, min(hi, v))
            return h - 4 - (v - lo) / (hi - lo) * (h - 10)
        yexp = y_of(exp)
        c.create_line(0, yexp, w, yexp, fill="#2f6a4a", dash=(3, 3))
        c.create_text(4, yexp - 7, text="%dms" % exp, fill="#3ddc84",
                      font=("Consolas", 7), anchor="w")
        pts = []
        n = len(st.deltas)
        for i, v in enumerate(st.deltas):
            x = 2 + i * (w - 4) / max(1, min(120, n - 1) if n > 1 else 1)
            pts += [x, y_of(v)]
        if len(pts) >= 4:
            c.create_line(*pts, fill="#4ea1ff", width=2, smooth=False)
        lx, ly = pts[-2], pts[-1]
        c.create_oval(lx - 3, ly - 3, lx + 3, ly + 3, fill="#7cc0ff", outline="")

    def _tick(self):
        st = self.st
        if st.connected and st.last_hb_wall:
            gap = time.time() - st.last_hb_wall
            exp = 512 * 256 / float(st.rate or 44100)
            if gap > max(9.0, exp * 2.2):
                self.lbl_watch()
        self.after(1000, self._tick)

    _watch_warned = None

    def lbl_watch(self):
        if self._watch_warned and time.time() - self._watch_warned < 6:
            return
        self._watch_warned = time.time()
        self._log("[界面] ⚠ 超过 %.0f s 没有心跳：固件可能卡死/正在重启"
                  % (time.time() - self.st.last_hb_wall), "warn")

    def _jump_track(self, ev):
        sel = self.lb_tracks.curselection()
        if not sel:
            return
        target = int(sel[0])
        n = self.st.track_n or len(self.st.tracks)
        if not n:
            return
        steps = (target - self.st.track_idx) % n
        if steps == 0:
            return
        self._log("[界面] 连发 n × %d 跳到 [%d]" % (steps, target), "sys")
        for i in range(steps):
            self.after(350 * i, lambda: self.cmd("n"))

    def _on_close(self):
        self.stop_flag.set()
        try:
            if self.ser:
                self.ser.close()
        except Exception:
            pass
        self.destroy()


# ---------------- 自检：不需要界面和板子 ----------------
def selftest():
    import io
    sample = [
        "sd_player v12: SD -> (Helix MP3 | PCM WAV) -> I2S",
        "sd mounted",
        "---- 5 track(s) ----",
        "  [0]* 01_44k_st.mp3",
        "  [1]  02_22k_mono.mp3",
        "  [2]  03_48k_st.wav",
        "  [3]  04_44k_st.wav",
        "  [4]  05_22k_mono.wav",
        "---------------------",
        "",
        "[1/5] 01_44k_st.mp3 (2134560 B)",
        "mp3: 44100 Hz, 128 kbps, 2 ch",
        "Connecting PIO I2S audio",
        "i2s running at 44100 Hz",
        "[1/5] 01_44k_st.mp3  loop=0 pos=54126/2134560 44kHz mp3 vol=70% t=10895ms(+2925)",
        "[1/5] 01_44k_st.mp3  loop=0 pos=104282/2134560 44kHz mp3 vol=70% t=13870ms(+2975)",
        "vol=45%",
        "vol=0% (muted)",
        "[2/5] 02_22k_mono.mp3 (468000 B)",
        "mp3: 22050 Hz, 64 kbps, 1 ch",
        "rate change 44100 -> 22050 Hz",
        "[2/5] 02_22k_mono.mp3  loop=1 pos=9000/468000 22kHz mp3 t=40000ms(+5944)",
        "[3/5] 03_48k_st.wav (2880000 B)",
        "wav: 48000 Hz, 2 ch, 16 bit, data 2880000 B, 15000 ms",
        "[3/5] 03_48k_st.wav  loop=0 pos=288000/2880000 48kHz wav t=43000ms(+2731)",
        "paused=1",
        "boot#2 wdt_reason=1",
        "f_mount failed: FR_NO_FILESYSTEM (13) —— 卡没插好 / 不是 FAT32?",
    ]
    app = App.__new__(App)          # 不初始化 Tk，只测解析
    app.st = State()
    app.txt = FakeText()
    app.logfile = None
    app.var_showhb = FakeVar(True)
    app.var_autoscroll = FakeVar(False)
    app.grid_stats = {k: FakeLabel() for k in
                      ["格式", "采样率", "码率/声道", "心跳间隔", "音量", "已循环", "启动失败"]}
    app.vol_var = FakeIntVar()
    app.lb_vol = FakeLabel()
    app._vol_sent = 0.0
    app._vol_echo = False
    app._vol_job = None
    app.cmd = lambda c: None
    app.trace = None
    app.lb_track = FakeLabel(); app.lb_sub = FakeLabel(); app.lb_pos = FakeLabel()
    app.lb_meta = FakeLabel(); app.pb = FakeLabel(); app.btn_pause = FakeLabel()
    app.lb_tracks = FakeList(); app.cv = FakeCanvas()
    for name in ("_draw_curve", "_update_card"):
        pass
    out = []
    for ln in sample:
        App._on_line(app, ln)
    s = app.st
    ok = (s.track_n == 5 and s.track_name == "03_48k_st.wav" and s.rate == 48000
          and s.fmt == "wav" and abs(s.dur_s - 15.0) < 0.01 and s.paused is True
          and s.boot_fail == 2 and len(s.tracks) == 5 and s.loops == 0
          and s.vol == 0 and s.muted is True)
    print("曲目表:", s.tracks)
    print("末尾状态: track=%s n=%d rate=%d fmt=%s dur=%.2fs loopy=%d boot_fail=%d paused=%s"
          % (s.track_name, s.track_n, s.rate, s.fmt, s.dur_s, s.loops, s.boot_fail, s.paused))
    print("解析自检:", "通过" if ok else "失败")
    print("日志行数:", len(app.txt.buf))
    return 0 if ok else 1


class FakeText:
    def __init__(self): self.buf = []
    def insert(self, *a): self.buf.append(a[1])
    def index(self, *a): return "1.0"
    def delete(self, *a): pass
    def see(self, *a): pass
    def get(self, *a): return "".join(self.buf)


class FakeVar:
    def __init__(self, v): self.v = v
    def get(self): return self.v


class FakeIntVar(FakeVar):
    def __init__(self, v=100): super().__init__(v)
    def set(self, v): self.v = v


class FakeLabel:
    def __init__(self): self.t = ""
    def configure(self, **k):
        if "text" in k: self.t = k["text"]
    def pack(self, *a, **k): pass
    def grid(self, *a, **k): pass


class FakeList:
    def __init__(self): self.items = []
    def delete(self, *a): self.items = []
    def insert(self, i, s): self.items.append(s)
    def curselection(self): return ()


class FakeCanvas:
    def __init__(self): self.h = {}
    def __getitem__(self, k): return 88
    def delete(self, *a): pass
    def create_rectangle(self, *a, **k): pass
    def create_line(self, *a, **k): pass
    def create_text(self, *a, **k): pass
    def create_oval(self, *a, **k): pass
    def winfo_width(self): return 300


def main():
    if "--selftest" in sys.argv:
        sys.exit(selftest())
    try:
        app = App()
        if "--trace" in sys.argv:
            app.trace = os.path.abspath(sys.argv[sys.argv.index("--trace") + 1])
        app.mainloop()
    except Exception:
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                               "pico_gui_error.log"), "w", encoding="utf-8") as f:
            f.write(traceback.format_exc())
        raise


if __name__ == "__main__":
    main()
