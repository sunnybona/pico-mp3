/* mp3_info.c
 * this example extracts the header information from an mp3 file
 *
 * Copyright (c) 2026 Daniel Monahan
 */

#include <stdio.h>

#if PICO_ON_DEVICE
#include "pico/stdlib.h"
#endif

#include "f_util.h"
#include "ff.h"

FRESULT ls_dir(const char* path) {
  FRESULT res;
  DIR dir;
  FILINFO fno;

  res = f_opendir(&dir, path);
  if (res != FR_OK) {
    panic("f_opendir error: %s (%d)\n", FRESULT_str(res), res);
  }

  for (;;) {
    res = f_readdir(&dir, &fno);
    if (res != FR_OK || fno.fname[0] == 0) {
      break; // error or end of dir reached
    }
    if (fno.fattrib & AM_DIR) {
      printf(" [DIR] %s\n", fno.fname);
    } 
    else {
      printf("%9lu B  %s\n", (unsigned long)fno.fsize, fno.fname);
    }
  }
  f_closedir(&dir);
  return res;
}

void print_hex(const uint8_t *buf, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    printf("%02X ", buf[i]);
  }
  printf("\n");
}

uint32_t synchsafe_to_u32(const uint8_t buf[4]) {
  return ((uint32_t)(buf[0] & 0x7F) << 21) |
         ((uint32_t)(buf[1] & 0x7F) << 14) |
         ((uint32_t)(buf[2] & 0x7F) << 7)  |
         ((uint32_t)(buf[3] & 0x7F));
}

int main(void) {
  stdio_init_all();
  
  while(!stdio_usb_connected()) {
    sleep_ms(100);
  }

  puts("running mp3_info.c: opening sd card and printing header as HEX");

  /* create and mount file system to device root */
  FATFS fs;
  FRESULT fr = f_mount(&fs, "", 1);
  if (FR_OK != fr) {
    printf("f_mount error: %s (%d)\n", FRESULT_str(fr), fr);
    while (true) {
      sleep_ms(100);
    }
  }

  FIL fil;
  const char* const filename = "plantasia-01.mp3";
  fr = f_open(&fil, filename, FA_OPEN_EXISTING | FA_READ);
  if (FR_OK != fr && FR_EXIST != fr) {
    printf("f_open error: %s (%d)\n", FRESULT_str(fr), fr);
    while (true) {
      sleep_ms(100);
    }
  }

  uint8_t buff[10] = {0};
  uint br;
  fr = f_read(&fil, buff, 10, &br);
  if (FR_OK != fr) {
    printf("f_read failed\n");
    while (true) {
      sleep_ms(100);
    }
  }

  while(true) {
    int c = getchar_timeout_us(0);
    if (c > 0) {
      ls_dir("");
      printf("reading ID3 tag\n");
      printf("TAG: %.3s\n", buff);
      printf("VERSION: %u\n", buff[3]);
      printf("REVISION: %u\n", buff[4]);
      printf("FLAGS: %02X\n", buff[5]);
      printf("SIZE: %02X %02X %02X %02X\n", buff[6], buff[7], buff[8], buff[9]);
      printf("bytes read: %d\n", br);
      printf("tag size: %u\n", synchsafe_to_u32(&buff[6]));
    }
    else {
      sleep_ms(100);
    }
  }

  fr = f_close(&fil);
  if (FR_OK != fr) {
      printf("f_close error: %s (%d)\n", FRESULT_str(fr), fr);
  }

  return 0;
}
