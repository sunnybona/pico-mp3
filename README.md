# pico-mp3 · RP2040 SD 卡 MP3 / WAV 播放器

在 **RP2040-Zero（16 MB flash） + MAX98357A（或 PCM5102A）** 上播放 SD 卡里的音乐：
根目录放 `.mp3` / `.wav`，上电自动扫描、按文件头识别格式、循环播放，可串口或上位机切歌 / 调音量。

本仓库基于 [danielkm-ee/pico-mp3](https://github.com/danielkm-ee/pico-mp3) 扩展，
主程序 `examples/sd_player.c` 为本仓库新增。

---

## 功能

| 项目 | 说明 |
| --- | --- |
| 格式识别 | 读文件头判断：`RIFF/WAVE` → WAV，`0xFF Ex` 帧同步 → MP3；不靠扩展名 |
| MP3 解码 | Helix 定点解码器（纯整数、无堆分配），44.1 kHz 立体声在 125 MHz 下约 **1.87x 实时** |
| WAV 播放 | 解析 RIFF 头，16 bit PCM 直接送 I2S，零解码开销 |
| 采样率 | 8 k – 48 k 自动跟随；切歌时动态重配 I2S 的 PIO 分频，不重启 SM/DMA |
| 音量 | 数字增益 0–150 %，带硬限幅（>100 % 不翻负），实时生效 |
| 缓存 | 4 KB 读块 + 12 个音频缓冲（约 70 ms 抗卡顿余量） |
| 稳定性 | 看门狗 8 s；出错不空转刷屏；连续 3 次启动失败自动进 BOOTSEL |
| 自检 | 内置 1 kHz 恒幅正弦，用于区分"数字侧起伏"与"电源/功放起伏" |

## 接线

| I2S（MAX98357A / PCM5102A） | RP2040 |
| --- | --- |
| DIN / SDIN | GP11 |
| BCLK / BCK | GP12 |
| LRCLK / LRCK | GP13 |
| VIN | 5 V（VBUS），**不要**从 3V3 取电 |
| GND | GND |

| SD 卡（SPI0） | RP2040 |
| --- | --- |
| MISO | GP4 |
| CS | GP5 |
| SCLK | GP6 |
| MOSI | GP7 |

> SD 卡的 SPI 固定用 DMA 通道 2 / 3（`hw_config.c` 里 `use_static_dma_channels = true`），
> I2S 占用通道 0。若两者抢同一个通道，`audio_i2s_setup()` 会在关中断的临界区里 panic（表现为串口无输出、无限重启）。

## 构建

依赖：Pico SDK 2.x、pico-extras、`arm-none-eabi` 工具链、CMake ≥ 3.13、Ninja。

```bat
git clone --recurse-submodules https://github.com/sunnybona/pico-mp3.git
cd pico-mp3

set PICO_SDK_PATH=C:\pico-sdk-2
set PICO_EXTRAS_PATH=C:\pico-extras

cmake -B build -DPICO_BOARD=waveshare_rp2040_zero -G Ninja
cmake --build build --target sd_player
```

产物：`build/sd_player.uf2`

## 烧写

首次：按住 BOOTSEL 插 USB，把 `sd_player.uf2` 拖到 `RPI-RP2` 盘。

之后不用再按按键，三种软进 BOOTSEL 的方式：

1. 串口发 `b`（固件在跑时有效）；
2. 串口工具把波特率设为 **1200** 打开再关闭（固件卡死也能触发）；
3. `picotool load -f -x build/sd_player.uf2` 一次完成烧写并运行。

## 串口命令（115200 8N1）

| 键 | 作用 |
| --- | --- |
| `n` | 下一首 |
| `p` | 暂停 / 继续 |
| `r` | 本首从头 |
| `l` | 列出曲目 |
| `b` | 进 BOOTSEL |
| `t` | 内置 1 kHz 测试音开关 |
| `v075` | 音量直接设成 75 %（三位数，000–150） |
| `+` / `-` | 音量 ±5 % |
| `m` | 静音开 / 关 |

心跳每 512 个缓冲（44.1 kHz 约 2.97 s）一行：

```
[1/5] 01_song.mp3  loop=0 pos=289187/2134560 44kHz mp3 vol=100% t=21826ms(+2976)
```

## 上位机（可选）

`tools/pico_player_gui.py` 是 Tk 写的控制界面：端口自动连接、曲目表、进度条、实时指标、音量滑块、缓冲节拍曲线。

```bat
pip install pyserial
python tools\pico_player_gui.py
```

## 常见问题

**声音忽大忽小、偶有杂音、放一会儿突然变响一次**

先分清数字侧还是模拟侧：串口发 `t` 播内置恒音，全程不读 SD。

- 恒音稳 → 数码链路没问题，是**功放电源跌落或削顶**：VIN 就近并 470 µF + 100 nF，音量降到 50–60 % 复听，SPI 与喇叭线分开走、地线缩短。
- 恒音也在抖 → 纯供电 / 功放问题，与固件无关。

固件侧已实测：单缓冲装填最长 ≈19 ms（缓冲时长 5.8 ms @44.1 k，队列留了 70 ms 余量），相邻输出样本跳变 <8000，无丢块、无读卡失败。

> 不要为了"容错"把 SD 的 SPI 降到 3.9 MHz（`hw_config.c` 的 `SD_BAUD_DIV` 改成 32）：补数会慢到 41 ms，反而造成明显卡顿。保持默认 8（15.6 MHz）。

**`f_mount failed` / `Timeout waiting for card`**
卡没插到位，或不是 FAT32。重插即可，与 SPI 速度无关。

**切歌后没声音 / 采样率不对**
不同采样率切歌会重配 PIO 分频并打印 `rate change A -> B Hz`；卡住就发 `r` 重来。

## 许可

- Helix MP3 解码器：Helix DNA Client technology included. Copyright (c) RealNetworks, Inc., 1995-2002。
  源码来自 [roge-rm/helix-mp3-pico](https://github.com/roge-rm/helix-mp3-pico)，按其许可使用。
- SD 卡驱动：[carlk3/no-OS-FatFS-SD-SDIO-SPI-RPi-Pico](https://github.com/carlk3/no-OS-FatFS-SD-SDIO-SPI-RPi-Pico)（子模块）。
- 其余代码沿用上游 [danielkm-ee/pico-mp3](https://github.com/danielkm-ee/pico-mp3)。
