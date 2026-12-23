# pico-mp3 —— RP2040-Zero(16 MB) + MAX98357A 的 SD 卡 MP3 / WAV 播放器
#
# 默认目标：sd_player
#   cmake -B build -DPICO_BOARD=waveshare_rp2040_zero -G Ninja
#   cmake --build build --target sd_player

cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD waveshare_rp2040_zero)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(pico_sdk_import)
include(pico_extras_import)

project(pico_mp3 C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

# SD 卡驱动（子模块，SPI 模式）
add_subdirectory(lib/no-OS-FatFS-SD-SDIO-SPI-RPi-Pico/src)

# 统一的可执行目标设置
function(pico_mp3_executable name)
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  pico_enable_stdio_usb(${name} 1)
  pico_enable_stdio_uart(${name} 0)
  # 软进 BOOTSEL 的两条通道，不依赖 SDK 默认值：
  #   1) 主机把波特率设成 1200 → 板子重启进 BOOTSEL
  #   2) VENDOR 接口 → picotool reboot -u 可用
  target_compile_definitions(${name} PRIVATE
    PICO_ENABLE_USB_RESET_VIA_BAUD_RATE=1
    PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1)
  pico_add_extra_outputs(${name})
endfunction()

# ---------------------------------------------------------------- Helix 定点 MP3 解码器
# 纯整数、无堆分配，M0+ 上 44.1 kHz 立体声约 1.87x 实时。
# Helix DNA Client technology included. Copyright (c) RealNetworks, Inc., 1995-2002.
file(GLOB HELIX_SRC ${CMAKE_CURRENT_SOURCE_DIR}/lib/helix/*.c)
add_library(helix_pico STATIC ${HELIX_SRC})
target_include_directories(helix_pico PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/lib/helix)
target_compile_options(helix_pico PRIVATE -O2 -funroll-loops)
target_link_libraries(helix_pico pico_stdlib)

# ---------------------------------------------------------------- 主程序
# SD 卡统一播放器：扫描根目录 .mp3 / .wav，按文件头自动识别，循环播放
add_executable(sd_player EXCLUDE_FROM_ALL
  examples/sd_player.c hw_config.c)
target_link_libraries(sd_player
  pico_stdlib hardware_pio pico_audio_i2s helix_pico
  no-OS-FatFS-SD-SDIO-SPI-RPi-Pico)
target_compile_definitions(sd_player PRIVATE USE_PRINTF)
pico_override_flash_size(sd_player 16777216)     # 板子是 16 MB flash
pico_mp3_executable(sd_player)

# ---------------------------------------------------------------- 上游示例（保留）
# I2S 正弦测试音
add_executable(sine EXCLUDE_FROM_ALL examples/sine.c)
target_link_libraries(sine pico_stdlib hardware_pio pico_audio_i2s)
pico_mp3_executable(sine)

# 挂载 SD 卡并列出文件
add_executable(sd_test EXCLUDE_FROM_ALL examples/sd_test.c hw_config.c)
target_link_libraries(sd_test pico_stdlib no-OS-FatFS-SD-SDIO-SPI-RPi-Pico)
target_compile_definitions(sd_test PRIVATE USE_PRINTF)
pico_mp3_executable(sd_test)

# 打印 MP3 帧头
add_executable(mp3_info EXCLUDE_FROM_ALL examples/mp3_info.c hw_config.c)
target_link_libraries(mp3_info pico_stdlib no-OS-FatFS-SD-SDIO-SPI-RPi-Pico)
target_compile_definitions(mp3_info PRIVATE USE_PRINTF)
pico_mp3_executable(mp3_info)
