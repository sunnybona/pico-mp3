/**
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 * Modifications copyright (c) 2026 Daniel Monahan
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Derived from pico-playground/audio/sine_wave/sine_wave.c
 */

#include <stdio.h>
#include <math.h>           /* for sine table*/
#include "config.h"

#if PICO_ON_DEVICE
#include "pico/stdlib.h"
#include "pico/audio_i2s.h"
#include "hardware/pio.h"
#include "hardware/dma.h"

#include "pico/binary_info.h"
bi_decl(bi_3pins_with_names(PICO_AUDIO_I2S_DATA_PIN, "I2S DIN",
      PICO_AUDIO_I2S_CLOCK_PIN_BASE, "I2S BCK",
      PICO_AUDIO_I2S_CLOCK_PIN_BASE+1, "I2S LRCK")
    );
#endif


/* starting with sine wave (pico-playground sine_wave.c used as reference) */
#define SINE_WAVE_TABLE_LEN 2048
#define SAMPLES_PER_BUFFER  256

static int16_t sine_wave_table[SINE_WAVE_TABLE_LEN];

struct audio_buffer_pool *init_audio() {
  static audio_format_t audio_format = {
    .format         = AUDIO_BUFFER_FORMAT_PCM_S16, /* from audio.h ?? */
    .sample_freq    = I2S_HZ,   /* 之前硬编码 24000，config.h 的 I2S_HZ 是死宏 */  /* maybe I2S_HZ = 44.1kHz should be used */
    .channel_count  = 2,
  };

  static struct audio_buffer_format producer_format = {
    .format = &audio_format,
    .sample_stride = 4
  };

  struct audio_buffer_pool *producer_pool = audio_new_producer_pool(&producer_format, 8,
                                                                      SAMPLES_PER_BUFFER);
  bool __unused ok;
  const struct audio_format *output_format;

  struct audio_i2s_config config = {
    .data_pin       = PICO_AUDIO_I2S_DATA_PIN,
    .clock_pin_base = PICO_AUDIO_I2S_CLOCK_PIN_BASE,
    .dma_channel    = 0,   /* 由 audio_i2s_setup 内部 dma_channel_claim()，这里不能再预先 claim */
    .pio_sm         = 0,
  };

  output_format = audio_i2s_setup(&audio_format, &config);
  if (!output_format) {
    panic("PicoAudio: Unable to open audio device.\n");
  }

  ok = audio_i2s_connect(producer_pool);
  assert(ok);
  audio_i2s_set_enabled(true);
  return producer_pool;
}

int main() {
  
  stdio_init_all();

  for (int i = 0; i < SINE_WAVE_TABLE_LEN; ++i) {
    sine_wave_table[i] = 32767 * cosf(i * 2 * (float) (M_PI / SINE_WAVE_TABLE_LEN));
  }

  struct audio_buffer_pool *ap = init_audio();
  uint32_t step = 0x00200000;
  uint32_t pos  = 0;
  uint32_t pos_max  = 0x00010000 * SINE_WAVE_TABLE_LEN;
  uint     vol      = 128;

  while (true) {
    int c = getchar_timeout_us(0);
    if (c >= 0) {
      if (c == '-' && vol) vol -= 4;
      if ((c == '=' || c == '+') && vol < 255) vol += 4;
      if (c == '[' && step > 0x00010000) step -= 0x00010000;
      if (c == ']' && step < (SINE_WAVE_TABLE_LEN / 16) * 0x00200000) step += 0x00010000;
      if (c == 'q') break;
      printf("vol = %d, step = %d     \r", vol, step >>16);
    }

    struct audio_buffer *buffer = take_audio_buffer(ap, true);
    int16_t *samples = (int16_t *) buffer->buffer->bytes;
    for (uint i = 0; i < buffer->max_sample_count; ++i) {
      int16_t data = (vol * sine_wave_table[pos >> 16u]) >> 8u;

      // channels are interleaved, store sine wave in each channel
      samples[2*i]    = data;
      samples[2*i+1]  = data;
      pos += step;
      if (pos >= pos_max) pos -= pos_max;
    }
    buffer->sample_count = buffer->max_sample_count;
    give_audio_buffer(ap, buffer);
  }
  puts("\n");
  return 0;
}


