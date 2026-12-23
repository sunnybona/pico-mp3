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
#include <string.h>

typedef struct {
  char id[4];
  uint8_t version;
  uint8_t revision;
  uint8_t flag;
  uint32_t size;
} id3_header_t;

typedef struct {
  FIL fp;
  FILINFO fno;
  id3_header_t tag;
} mp3_t;

void print_hex(const uint8_t *buf, size_t len);
uint32_t synchsafe_to_u32(const uint8_t buf[4]);
void print_id3(id3_header_t *tag);
uint8_t read_id3(id3_header_t *tag, const uint8_t* buf);
FRESULT ls_dir(const char* path);


int main(void) {
  FATFS fs;
  FIL fp;
  FRESULT fr;
  uint8_t buff[16] = {0};
  uint br;
  id3_header_t tag = {0};
  const char* const filename = "plantasia-01.mp3";

  stdio_init_all();
  while(!stdio_usb_connected()) {
    sleep_ms(100);
  }
  puts("running mp3_info.c: opening sd card and printing id3 header");

  /* create and mount file system to device root */
  fr = f_mount(&fs, "", 1);
  if (FR_OK != fr) {
    printf("f_mount error: %s (%d)\n", FRESULT_str(fr), fr);
    while (true) {
      sleep_ms(100);
    }
  }

  /* open file for reading */
  fr = f_open(&fp, filename, FA_OPEN_EXISTING | FA_READ);
  if (FR_OK != fr) {
    printf("f_open error: %s (%d)\n", FRESULT_str(fr), fr);
    while (true) {
      sleep_ms(100);
    }
  }

  fr = f_read(&fp, buff, 10, &br);
  if (FR_OK != fr) {
    printf("f_read error: %s (%d)\n", FRESULT_str(fr), fr);
    while (true) {
      sleep_ms(100);
    }
  }

  if (read_id3(&tag, buff) != 0) {
    printf("read_id3 error: buffer does not include ID3 tag\n");
    while (true) {
      sleep_ms(100);
    }
  }
  
  /* go to start of audio, end of tag size */
  fr = f_lseek(&fp, tag.size + 10);
  if (FR_OK != fr) {
    printf("f_lseek error: %s (%d)\n", FRESULT_str(fr), fr);
    while (true) {
      sleep_ms(100);
    }
  }

  /* read first line of audio */
  fr = f_read(&fp, buff, 16, &br);
  if (FR_OK != fr) {
    printf("f_read error: %s (%d)\n", FRESULT_str(fr), fr);
    while (true) {
      sleep_ms(100);
    }
  }

  while(true) {
    int c = getchar_timeout_us(0);
    if (c > 0) {
      ls_dir("");
      printf("reading ID3 tag\n");
      printf("bytes read: %d\n", br);
      print_id3(&tag);
      print_hex(buff, sizeof(buff));
    }
    else {
      sleep_ms(100);
    }
  }

  fr = f_close(&fp);
  if (FR_OK != fr) {
      printf("f_close error: %s (%d)\n", FRESULT_str(fr), fr);
  }

  return 0;
}

/* copies id3 header contents from uint8_t buf[10] to a id3_header_t object */
uint8_t read_id3(id3_header_t *tag, const uint8_t* buf) {
  if (memcmp(buf, "ID3", 3) == 0) {
    memcpy(tag->id, buf, 3);
    tag->id[3] = '\0';
    tag->version = buf[3];
    tag->revision = buf[4];
    tag->flag = buf[5];
    tag->size = synchsafe_to_u32(&buf[6]);
    return 0;
  }
  else {
    return 1;
  }
}

void print_id3(id3_header_t *tag) {
      printf("+= ID3 HEADER CONTENTS =+\n");
      printf("TAG: %.3s\n", tag->id);
      printf("VERSION: %u\n", tag->version);
      printf("REVISION: %u\n", tag->revision);
      printf("FLAGS: %02X\n", tag->flag);
      printf("SIZE (int): %u\n", tag->size);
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

