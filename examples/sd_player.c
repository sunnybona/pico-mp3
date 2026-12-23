/* sd_player.c
 * SD 卡统一播放器：自动识别 MP3 / WAV，解码后送 I2S(MAX98357A) 循环播放
 *
 *   MP3 → Helix 定点解码（纯整数，M0+ 上 44.1k 立体声 1.87x 实时）
 *   WAV → 解析 RIFF 头，PCM 直接送（零解码）
 *
 * 卡的根目录下放 .mp3 / .wav 即可，按文件名顺序播放，可串口切歌。
 * 引脚：DIN=GP11 / BCLK=GP12 / LRCLK=GP13；SD：MISO=GP4 / CS=GP5 / SCLK=GP6 / MOSI=GP7
 *
 * 串口命令：n=下一首  p=暂停  r=本首从头  l=列出曲目  b=进 BOOTSEL
 *           音量：v<000..150> 直接设（三位数，如 v075）  +=加 5%  -=减 5%  m=静音开/关
 * 许可：Helix DNA Client technology included. Copyright (c) RealNetworks, Inc.,
 * 1995-2002. All rights reserved. 源码 https://github.com/roge-rm/helix-mp3-pico
 */

#include <stdio.h>
#include <string.h>
#include <strings.h>      /* strcasecmp */
#include <ctype.h>

#include "config.h"

#if PICO_ON_DEVICE
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "pico/bootrom.h"
#include "pico/audio_i2s.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/watchdog.h"
#include "pico/binary_info.h"

bi_decl(bi_3pins_with_names(PICO_AUDIO_I2S_DATA_PIN, "I2S DIN",
      PICO_AUDIO_I2S_CLOCK_PIN_BASE, "I2S BCK",
      PICO_AUDIO_I2S_CLOCK_PIN_BASE+1, "I2S LRCK"));
#endif

#include "f_util.h"
#include "ff.h"
#include "hw_config.h"
#include "sd_card.h"

#include "helix_mp3_pico.h"

#define SAMPLES_PER_BUFFER 256
#define RING_SAMPLES       4096
#define MAX_TRACKS         16
#define NAME_LEN           256

static FATFS fs;
static FIL   fil;

static char track_name[MAX_TRACKS][NAME_LEN];
static int  track_n = 0, track_cur = 0;

enum { FMT_NONE = 0, FMT_MP3, FMT_WAV };
static int cur_fmt = FMT_NONE;

/* ---------------- 输入缓冲 ----------------
 * 一次 12 KB 的读块在 15.6 MHz SPI 上要 6.3 ms，而一个音频缓冲只有 5.8 ms —— 读块太大会让
 * 装缓冲的耗时经常超过缓冲时长，I2S 队列被抽干（听感就是"声音忽大忽小"）。
 * 缩到 4 KB：一次补数只要 2.1 ms，稳稳落在缓冲时长以内。 */
#define IN_BUF_SIZE 4096
static uint8_t in_buf[IN_BUF_SIZE];
static int     in_pos = 0, in_len = 0;
static bool    in_eof = false;

/* WAV 元数据 */
static uint32_t wav_rate = 0, wav_data_len = 0, wav_block = 0, wav_pos = 0;
static uint16_t wav_ch = 0;

/* MP3 */
static uint8_t  pool[HELIX_MP3_POOL_BYTES] __attribute__((aligned(4)));
static HMP3Decoder dec = NULL;
static int16_t  pcm[HELIX_MP3_PCM_SAMPLES];

/* 解码后的立体声环形缓冲 */
static int16_t  ring[RING_SAMPLES];
static uint32_t ring_r = 0, ring_w = 0, ring_n = 0;

static uint32_t loops = 0;
static uint32_t cur_rate = 0;
static struct audio_buffer_pool *ap = NULL;

/* ---------------- 音量（数字增益，0..150%） ---------------- */
#define VOL_MAX 150
static int vol_pct   = 100;      /* 当前增益，百分比 */
static int vol_saved = 100;      /* 静音前的值，m 键用来恢复 */
static bool vol_mute = false;

static inline int16_t vol_apply(int16_t s) {
    if (vol_pct == 100) return s;                /* 常见情况，零开销 */
    int32_t v = (int32_t) s * vol_pct;
    v /= 100;
    if (v > 32767)  v = 32767;                   /* 增益 >100% 时硬限幅，别让它翻负 */
    if (v < -32768) v = -32768;
    return (int16_t) v;
}

/* ---------------- 内置测试音（硬件自检用，t 键开关） ----------------
 * 恒定电平正弦，不经过 SD 与解码：用来区分"数字侧在起伏"还是"电源/功放在起伏"。 */
#include <math.h>
#define TONE_AMP 12000            /* ≈ -8.7 dBFS，不削顶 */
#define TONE_HZ  1000
static int16_t tone_tab[256];
static bool    tone_on = false;
static uint32_t tone_phase = 0, tone_step = 0;

static void tone_init(void) {
    for (int i = 0; i < 256; i++) tone_tab[i] = (int16_t) (TONE_AMP * sinf(2.0f * 3.14159265358979f * i / 256.0f));
}

static void tone_set_rate(uint32_t fs) {
    if (fs) tone_step = (uint32_t) ((double) TONE_HZ * 4294967296.0 / (double) fs);
}

static inline int16_t tone_next(void) {
    int16_t s = tone_tab[(tone_phase >> 24) & 0xFF];
    tone_phase += tone_step;
    return s;
}

static void vol_report(void) {
    printf("vol=%d%%%s\n", vol_pct, vol_mute ? " (muted)" : "");
}

/* 无阻塞的 v<三位数> 解析：v 之后最多跟 3 个数字，凑满或遇到非数字就生效 */
static bool vol_cap = false;
static int  vol_acc = 0, vol_dig = 0;

static void vol_feed(int c) {
    if (c == 'v' || c == 'V') { vol_cap = true; vol_acc = 0; vol_dig = 0; return; }
    if (c >= '0' && c <= '9' && vol_cap) {
        vol_acc = vol_acc * 10 + (c - '0');
        if (++vol_dig >= 3) { vol_cap = false; vol_pct = vol_acc > VOL_MAX ? VOL_MAX : vol_acc; vol_mute = false; vol_report(); }
        return;
    }
    if (vol_cap) {                                /* 数字没凑满 3 位就来了别的键 */
        vol_cap = false;
        vol_pct = vol_acc > VOL_MAX ? VOL_MAX : vol_acc;
        vol_mute = false;
        vol_report();
    }
    if (c == '+' || c == '=') { vol_pct += 5;  if (vol_pct > VOL_MAX) vol_pct = VOL_MAX; vol_mute = false; vol_report(); }
    if (c == '-' || c == '_') { vol_pct -= 5;  if (vol_pct < 0) vol_pct = 0; vol_mute = false; vol_report(); }
    if (c == 'm' || c == 'M') {
        if (!vol_mute) { vol_saved = vol_pct ? vol_pct : 100; vol_pct = 0; vol_mute = true; }
        else           { vol_pct = vol_saved; vol_mute = false; }
        vol_report();
    }
}

/* ================= 文件读取 ================= */

static bool read_more(void) {
    if (in_pos > 0) {
        memmove(in_buf, in_buf + in_pos, (size_t) (in_len - in_pos));
        in_len -= in_pos;
        in_pos = 0;
    }
    if (in_len >= IN_BUF_SIZE) return true;
    if (in_eof) return false;
    UINT br = 0;
    if (f_read(&fil, in_buf + in_len, (UINT) (IN_BUF_SIZE - in_len), &br) != FR_OK) {
        in_eof = true;
        return false;
    }
    if (br == 0) { in_eof = true; return false; }
    in_len += (int) br;
    return true;
}

/* ================= WAV 头解析 ================= */

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}
static uint16_t rd16(const uint8_t *p) { return (uint16_t) (p[0] | (p[1] << 8)); }
static bool tag_is(const uint8_t *p, const char *t) { return memcmp(p, t, 4) == 0; }

/* 采样率动态跟随：pico-extras 的 consumer 每次取 buffer 都会比对 pool 的 sample_freq，
   不一致就重算 PIO 分频（wrap_consumer_take → update_pio_frequency）。
   所以切歌换采样率只要改这个字段，绝不能重新 init_audio（会二次 claim PIO SM / DMA 通道 → panic）。 */
static audio_format_t *g_fmt;
static void set_audio_rate(uint32_t fs) {
    if (g_fmt) g_fmt->sample_freq = fs;
    /* 直接按 pico-extras update_pio_frequency 的公式改 PIO 分频，
       不依赖内部 wrap_consumer_take 的自动跟随，也绝不重新 claim SM/DMA。 */
    uint32_t sys = clock_get_hz(clk_sys);
    uint32_t divider = sys * 4u / fs;
    pio_sm_set_clkdiv_int_frac(pio0, 0, (uint16_t) (divider >> 8u), (uint8_t) (divider & 0xffu));
    tone_set_rate(fs); tone_phase = 0;
    printf("i2s rate -> %lu Hz（clkdiv=%lu.%02lu）\n", (unsigned long) fs,
           (unsigned long) (divider >> 8u), (unsigned long) ((divider & 0xffu) * 100u / 256u));
}

/* 从文件开头读一块进来解析，成功则把文件指针落到 data 块起点 */
static bool wav_open_header(void) {
    in_pos = in_len = 0;
    in_eof = false;
    if (f_lseek(&fil, 0) != FR_OK) return false;   /* 嗅探时已读过 12 字节，这里必须回到 0 */
    if (!read_more()) return false;
    if (in_len < 44) return false;
    if (!tag_is(in_buf, "RIFF") || !tag_is(in_buf + 8, "WAVE")) return false;

    uint16_t fmt_tag = 0, ch = 0, bits = 0;
    uint32_t rate = 0, block = 0, data_off = 0, data_len = 0;
    uint32_t off = 12;

    while (off + 8 <= (uint32_t) in_len) {
        uint32_t sz = rd32(in_buf + off + 4);
        uint32_t body = off + 8;
        if (tag_is(in_buf + off, "fmt ") && sz >= 16) {
            fmt_tag = rd16(in_buf + body);
            ch      = rd16(in_buf + body + 2);
            rate    = rd32(in_buf + body + 4);
            block   = rd16(in_buf + body + 12);
            bits    = rd16(in_buf + body + 14);
        } else if (tag_is(in_buf + off, "data")) {
            data_off = body;
            data_len = sz;
            break;
        }
        off = body + sz + (sz & 1);
    }

    if (!data_off || fmt_tag != 1 || bits != 16 || (ch != 1 && ch != 2) || !rate) {
        printf("wav unsupported: tag=%u ch=%u bits=%u rate=%lu\n", fmt_tag, ch, bits, (unsigned long) rate);
        return false;
    }

    wav_rate     = rate;
    wav_ch       = ch;
    wav_block    = block ? block : (uint32_t) ch * 2;
    wav_data_len = data_len;
    wav_pos      = 0;

    if (f_lseek(&fil, data_off) != FR_OK) return false;
    in_pos = in_len = 0;
    in_eof = false;

    printf("wav: %lu Hz, %u ch, 16 bit, data %lu B, %lu ms\n",
           (unsigned long) wav_rate, wav_ch, (unsigned long) wav_data_len,
           (unsigned long) ((uint64_t) (wav_data_len / wav_block) * 1000u / wav_rate));
    return true;
}

/* ================= MP3 ================= */

/* 跳过 ID3v2，把文件指针落到第一个数据字节 */
static bool skip_id3(void) {
    uint8_t hdr[10];
    UINT br = 0;
    if (f_lseek(&fil, 0) != FR_OK) return false;
    if (f_read(&fil, hdr, 10, &br) != FR_OK || br < 10) return false;
    uint32_t total = 0;
    if (hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        uint32_t sz = ((uint32_t) hdr[6] << 21) | ((uint32_t) hdr[7] << 14) |
                      ((uint32_t) hdr[8] << 7)  |  (uint32_t) hdr[9];
        total = 10u + sz + ((hdr[5] & 0x10) ? 10u : 0u);
    }
    return f_lseek(&fil, total) == FR_OK;
}

static void ring_push(int16_t v) {
    if (ring_n >= RING_SAMPLES) return;
    ring[ring_w] = v;
    ring_w = (ring_w + 1) % RING_SAMPLES;
    ring_n++;
}

static bool ring_pop(int16_t *out) {
    if (!ring_n) return false;
    *out = ring[ring_r];
    ring_r = (ring_r + 1) % RING_SAMPLES;
    ring_n--;
    return true;
}

/* 解一帧 MP3 塞进环形缓冲；false 表示文件读完 */
static bool mp3_decode_one_frame(void) {
    int stall = 0;
    for (;;) {
        while ((in_len - in_pos) < 4096 && !in_eof) {
            if (!read_more()) break;
        }
        int avail = in_len - in_pos;
        if (avail <= 0) return false;

        int off = MP3FindSyncWord(in_buf + in_pos, avail);
        if (off < 0) {
            if (in_eof) return false;
            if (avail > 3) in_pos += avail - 3;      /* 留 3 字节防跨窗 */
            if (++stall > 64) return false;
            continue;
        }
        if (off > 0) { in_pos += off; continue; }

        unsigned char *p = in_buf + in_pos;
        int left = avail;
        int err = MP3Decode(dec, &p, &left, pcm, 0);
        int consumed = avail - left;
        if (consumed <= 0) {
            if (in_eof) return false;
            read_more();
            if (++stall > 64) return false;
            continue;
        }
        in_pos += consumed;

        if (err == ERR_MP3_MAINDATA_UNDERFLOW) continue;      /* 比特池未填满，正常 */
        if (err == ERR_MP3_INDATA_UNDERFLOW) {
            if (in_eof) return false;
            read_more();
            continue;
        }
        if (err) { if (++stall > 64) return false; continue; }

        MP3FrameInfo fi;
        MP3GetLastFrameInfo(dec, &fi);
        cur_rate = fi.samprate;

        if (fi.nChans == 2) {
            for (int i = 0; i < fi.outputSamps; i++) ring_push(pcm[i]);
        } else {
            for (int i = 0; i < fi.outputSamps; i++) { ring_push(pcm[i]); ring_push(pcm[i]); }
        }
        return true;
    }
}

static bool wav_next_sample(int16_t *v) {
    if (in_pos + 2 > in_len) {
        if (!read_more() || in_pos + 2 > in_len) return false;
    }
    *v = (int16_t) (in_buf[in_pos] | (in_buf[in_pos + 1] << 8));
    in_pos += 2;
    return true;
}

/* 取一个立体声帧；false = 本首放完 */
static bool next_frame(int16_t *l, int16_t *r) {
    if (cur_fmt == FMT_WAV) {
        if (wav_pos + wav_block > wav_data_len) return false;
        if (wav_ch == 2) {
            if (!wav_next_sample(l) || !wav_next_sample(r)) return false;
        } else {
            if (!wav_next_sample(l)) return false;
            *r = *l;
        }
        wav_pos += wav_block;
        return true;
    }

    if (!ring_pop(l)) {
        if (!mp3_decode_one_frame()) return false;
        if (!ring_pop(l)) *l = 0;
    }
    if (!ring_pop(r)) *r = *l;
    return true;
}

/* ================= I2S ================= */

static struct audio_buffer_pool *init_audio(uint32_t fs_hz) {
    static audio_format_t audio_format;
    static struct audio_buffer_format producer_format;
    static struct audio_i2s_config config;

   audio_format.format        = AUDIO_BUFFER_FORMAT_PCM_S16;
    audio_format.sample_freq   = fs_hz;
    audio_format.channel_count = 2;
    g_fmt = &audio_format;

    producer_format.format        = &audio_format;
    producer_format.sample_stride = 4;

    struct audio_buffer_pool *pp =
        audio_new_producer_pool(&producer_format, 12, SAMPLES_PER_BUFFER);   /* 12×5.8ms ≈ 70ms 抗卡顿余量 */
    if (!pp) { puts("producer pool alloc failed"); return NULL; }

    config.data_pin       = PICO_AUDIO_I2S_DATA_PIN;
    config.clock_pin_base = PICO_AUDIO_I2S_CLOCK_PIN_BASE;
    config.dma_channel    = 0;      /* I2S 占 DMA 0；SD 已固定到 2/3，不会再撞 */
    config.pio_sm         = 0;

    const struct audio_format *of = audio_i2s_setup(&audio_format, &config);
    if (!of) { puts("audio_i2s_setup failed"); return NULL; }
    if (!audio_i2s_connect(pp)) { puts("audio_i2s_connect failed"); return NULL; }
    audio_i2s_set_enabled(true);
    return pp;
}

/* ================= 曲目管理 ================= */

static bool has_ext(const char *n, const char *ext) {
    size_t L = strlen(n), E = strlen(ext);
    return L > E && strcasecmp(n + L - E, ext) == 0;
}

static void scan_tracks(void) {
    DIR dir;
    FILINFO fno;
    track_n = 0;
    if (f_opendir(&dir, "") != FR_OK) return;
    for (;;) {
        if (f_readdir(&dir, &fno) != FR_OK || fno.fname[0] == 0) break;
        if (fno.fattrib & AM_DIR) continue;
        if (!has_ext(fno.fname, ".mp3") && !has_ext(fno.fname, ".wav")) continue;
        if (track_n < MAX_TRACKS) {
            strncpy(track_name[track_n], fno.fname, NAME_LEN - 1);
            track_name[track_n][NAME_LEN - 1] = 0;
            track_n++;
        }
    }
    f_closedir(&dir);
}

static void list_tracks(void) {
    printf("---- %d track(s) ----\n", track_n);
    for (int i = 0; i < track_n; i++) printf("  [%d]%s %s\n", i, (i == track_cur ? "*" : " "), track_name[i]);
    puts("---------------------");
}

/* 打开一首，返回真实采样率；0 = 失败 */
static uint32_t open_track(int idx) {
    if (idx < 0 || idx >= track_n) return 0;

    if (cur_fmt == FMT_MP3 && dec) { MP3FreeDecoder(dec); dec = NULL; }
    if (fil.obj.fs) f_close(&fil);
    cur_fmt = FMT_NONE;
    in_pos = in_len = 0;
    in_eof = false;
    ring_r = ring_w = ring_n = 0;
    wav_pos = wav_data_len = 0;

    FRESULT fr = f_open(&fil, track_name[idx], FA_READ | FA_OPEN_EXISTING);
    if (fr != FR_OK) { printf("f_open(%s) failed: %s\n", track_name[idx], FRESULT_str(fr)); return 0; }

    track_cur = idx;
    printf("\n[%d/%d] %s (%lu B)\n", idx + 1, track_n, track_name[idx], (unsigned long) f_size(&fil));

    /* 嗅探头部：RIFF/WAVE → WAV，否则按 MP3 处理 */
    uint8_t magic[12];
    UINT br = 0;
    bool is_wave = false;
    if (f_read(&fil, magic, 12, &br) == FR_OK && br == 12)
        is_wave = tag_is(magic, "RIFF") && tag_is(magic + 8, "WAVE");

    if (is_wave) {
        if (!wav_open_header()) { f_close(&fil); return 0; }
        cur_fmt = FMT_WAV;
        cur_rate = wav_rate;
        loops = 0;
        return wav_rate;
    }

    /* MP3 */
    MP3SetPool(pool, sizeof(pool));
    dec = MP3InitDecoder();
    if (!dec) { puts("MP3InitDecoder failed"); f_close(&fil); return 0; }
    if (!skip_id3()) f_lseek(&fil, 0);
    cur_fmt = FMT_MP3;
    if (!mp3_decode_one_frame()) { printf("no mp3 frame in %s\n", track_name[idx]); f_close(&fil); return 0; }
    MP3FrameInfo fi;
    MP3GetLastFrameInfo(dec, &fi);
   printf("mp3: %d Hz, %d kbps, %d ch\n", fi.samprate, fi.bitrate / 1000, fi.nChans);
   cur_rate = (uint32_t) fi.samprate;
    loops = 0;
   return cur_rate;
}

static void restart_current(void) {
    int idx = track_cur;
    open_track(idx);
    ring_r = ring_w = ring_n = 0;
}

/* 出错别死等：保持串口活着，r=软重启重试（插好卡后不用再按 BOOTSEL），b=进 BOOTSEL */
static void idle_loop(const char *hint) {
    if (hint) printf("%s\n  -> 按 r 重启重试，按 b 进 BOOTSEL\n", hint);
    while (true) {
        int c = getchar_timeout_us(0);
        watchdog_update();
        if (c == 'b' || c == 'B') { puts("reboot to BOOTSEL ..."); sleep_ms(20); reset_usb_boot(0, 0); }
        if (c == 'r' || c == 'R') { puts("reboot in 200ms ..."); watchdog_hw->scratch[0] = 0; stdio_flush(); sleep_ms(200); watchdog_reboot(0, 0, 0); }
        sleep_ms(20);
    }
}

int main(void) {
    stdio_init_all();
    setvbuf(stdout, NULL, _IONBF, 0);   /* 无缓冲，逐字直出 */

    /* 兜底：连续 3 次启动都没走到"健康"就自己进 BOOTSEL，不用再按按键 */
    uint32_t boot_fail = watchdog_hw->scratch[0];
    if (boot_fail >= 3) {
        watchdog_hw->scratch[0] = 0;
        puts("!! 连续 3 次启动都没跑起来 -> 自动进 BOOTSEL");
        sleep_ms(300);
        reset_usb_boot(0, 0);
    }
    watchdog_hw->scratch[0] = boot_fail + 1;
    watchdog_enable(8000, 1);          /* 8s 不喂狗就自动重启 */

    while (!stdio_usb_connected()) { watchdog_update(); sleep_ms(100); }
    puts("\nsd_player v16: SD -> (Helix MP3 | PCM WAV) -> I2S   [音量: v<000-150> / + / - / m]");

    if (!sd_init_driver()) puts("sd_init_driver failed");
    FRESULT fr = f_mount(&fs, "", 1);
    if (fr != FR_OK) {
        printf("f_mount failed: %s (%d) —— 卡没插好 / 不是 FAT32?\n", FRESULT_str(fr), fr);
        idle_loop("f_mount failed —— 卡没插好 / 不是 FAT32?");
    }
    puts("sd mounted");

    scan_tracks();
    list_tracks();
    if (!track_n) idle_loop("卡上没有 .mp3/.wav");

    uint32_t rate = open_track(0);
    if (!rate) idle_loop("first track failed");

    ap = init_audio(rate);
    if (!ap) idle_loop("i2s init failed");
    printf("i2s running at %lu Hz\n", (unsigned long) rate);
    tone_init();
    tone_set_rate(rate);
    printf("enter loop\n");
    watchdog_hw->scratch[0] = 0;       /* 跑到这里就算启动成功，失败计数清零 */

    uint32_t buf_cnt = 0;
    bool paused = false;
    uint32_t t_last = to_ms_since_boot(get_absolute_time());

    while (true) {
        int c = getchar_timeout_us(0);
        if (c > 0) {
            vol_feed(c);                       /* 音量键优先吃掉，其余键下面处理 */
            if (c == 'b' || c == 'B') { puts("reboot to BOOTSEL ..."); sleep_ms(20); reset_usb_boot(0, 0); }
            if (c == 'p' || c == 'P') { paused = !paused; printf("paused=%d\n", paused); }
            if (c == 't' || c == 'T') {
                tone_on = !tone_on; tone_phase = 0; tone_set_rate(cur_rate);
                printf("tone=%d (%d Hz @ %d, vol=%d%%)\n", (int) tone_on, TONE_HZ, TONE_AMP, vol_pct);
            }
            if (c == 'r' || c == 'R') { restart_current(); puts("restart"); }
            if (c == 'l' || c == 'L') list_tracks();
            if (c == 'n' || c == 'N') {
                int nxt = (track_cur + 1) % track_n;
                uint32_t old_rate = cur_rate;          /* open_track 会改写 cur_rate，必须先存 */
                uint32_t r2 = open_track(nxt);
                if (r2 && r2 != old_rate) {
                    printf("rate change %lu -> %lu Hz\n", (unsigned long) old_rate, (unsigned long) r2);
                    set_audio_rate(r2);          /* 只改格式字段 + PIO 分频，不碰 SM/DMA */
                }
            }
        }

        struct audio_buffer *buffer = take_audio_buffer(ap, false);
        if (!buffer) { sleep_us(200); continue; }   /* 队列还满着，等一下（我们比 I2S 快） */

        int16_t *out = (int16_t *) buffer->buffer->bytes;
        for (uint i = 0; i < buffer->max_sample_count; i++) {
            int16_t l = 0, r = 0;
            if (tone_on) {
                int16_t s = tone_next();
                l = r = s;
            } else if (!paused) {
                if (!next_frame(&l, &r)) {
                    /* 本首放完 → 从头再来（单曲循环） */
                    if (cur_fmt == FMT_WAV) { wav_pos = 0; if (f_lseek(&fil, 0) != FR_OK) {} in_pos = in_len = 0; in_eof = false; }
                    else if (cur_fmt == FMT_MP3) { restart_current(); }
                    else idle_loop("曲目打不开（格式不支持？）");   /* 别空转刷屏 */
                    loops++;
                    if (!next_frame(&l, &r)) { l = r = 0; }
                }
            }
            out[2 * i]     = vol_apply(l);
            out[2 * i + 1] = vol_apply(r);
        }

        buffer->sample_count = buffer->max_sample_count;
        give_audio_buffer(ap, buffer);
        watchdog_update();

        /* 心跳：每 512 个缓冲（44.1k 约 2.97 s）一行，供上位机/串口观察 */
        if ((++buf_cnt & 0x1FF) == 0) {
            uint32_t now = to_ms_since_boot(get_absolute_time());
            printf("[%d/%d] %s  loop=%lu pos=%lu/%lu %lukHz%s vol=%d%%%s t=%lums(+%lu)\n",
                   track_cur + 1, track_n, track_name[track_cur],
                   (unsigned long) loops,
                   (unsigned long) f_tell(&fil), (unsigned long) f_size(&fil),
                   (unsigned long) (cur_rate / 1000),
                   (cur_fmt == FMT_WAV ? " wav" : " mp3"),
                   vol_pct,
                   tone_on ? " TONE" : "",
                   (unsigned long) now, (unsigned long) (now - t_last));
            t_last = now;
        }
    }
    return 0;
}
