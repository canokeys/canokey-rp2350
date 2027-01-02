/* SPDX-License-Identifier: Apache-2.0 */
#include <lfs.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "flash.h"
#include "flash_layout.h"
#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "pico/platform.h"
#include "port.h"

extern char __flash_binary_end;

#define LFS_CACHE_SIZE 512
#define RECORD_COUNT 0x70u
#define STAGE_NAME "st"
#define TEMP_NAME "tm"

static uint32_t block_offset(lfs_block_t block, lfs_off_t off) {
  return CANOKEY_LFS_OFFSET + block * FLASH_SECTOR_SIZE + off;
}

static int block_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buffer, lfs_size_t size) {
  (void)c;
  flash_read(block_offset(block, off), buffer, size);
  return 0;
}

static int block_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buffer,
                      lfs_size_t size) {
  (void)c;
  flash_program(block_offset(block, off), buffer, size);
  return 0;
}

static int block_erase(const struct lfs_config *c, lfs_block_t block) {
  (void)c;
  flash_erase(block_offset(block, 0));
  return 0;
}

static int block_sync(const struct lfs_config *c) {
  (void)c;
  return 0;
}

static uint8_t read_buffer[LFS_CACHE_SIZE] __attribute__((aligned(4)));
static uint8_t prog_buffer[LFS_CACHE_SIZE] __attribute__((aligned(4)));
static uint8_t lookahead_buffer[32] __attribute__((aligned(8)));
static uint8_t file_buffer[LFS_CACHE_SIZE] __attribute__((aligned(4)));

static const struct lfs_config lfs_cfg = {
    .read = block_read,
    .prog = block_prog,
    .erase = block_erase,
    .sync = block_sync,
    .read_size = 1,
    .prog_size = FLASH_PAGE_SIZE,
    .block_size = FLASH_SECTOR_SIZE,
    .block_count = CANOKEY_LFS_BLOCKS,
    .block_cycles = 500,
    .cache_size = LFS_CACHE_SIZE,
    .lookahead_size = sizeof(lookahead_buffer),
    .read_buffer = read_buffer,
    .prog_buffer = prog_buffer,
    .lookahead_buffer = lookahead_buffer,
};

static lfs_t lfs;
static bool mounted;
static bool staging;

static void record_name(uint8_t id, char name[3]) {
  static const char hex[] = "0123456789abcdef";
  name[0] = hex[id >> 4];
  name[1] = hex[id & 0x0f];
  name[2] = 0;
}

static int hex_id(const char *name) {
  if (name[0] == 0 || name[1] == 0 || name[2] != 0) return -1;
  unsigned value = 0;
  for (int i = 0; i < 2; ++i) {
    const char c = name[i];
    value <<= 4;
    if (c >= '0' && c <= '9')
      value |= (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f')
      value |= (unsigned)(c - 'a' + 10);
    else
      return -1;
  }
  return value < RECORD_COUNT ? (int)value : -1;
}

static int file_open(lfs_file_t *file, const char *name, int flags) {
  struct lfs_file_config cfg = {.buffer = file_buffer};
  return lfs_file_opencfg(&lfs, file, name, flags, &cfg);
}

int storage_foreign(void) {
  if (!mounted) return 0;
  lfs_dir_t dir;
  struct lfs_info info;
  if (lfs_dir_open(&lfs, &dir, "/") < 0) return -1;
  int foreign = 0;
  while (lfs_dir_read(&lfs, &dir, &info) > 0) {
    if (info.type != LFS_TYPE_REG) continue;
    if (strcmp(info.name, STAGE_NAME) == 0 || strcmp(info.name, TEMP_NAME) == 0) continue;
    if (hex_id(info.name) < 0) {
      foreign = 1;
      break;
    }
  }
  lfs_dir_close(&lfs, &dir);
  return foreign;
}

int storage_mount(void) {
  if ((uintptr_t)&__flash_binary_end > XIP_BASE + CANOKEY_LFS_OFFSET) return -1;
  if (mounted) return storage_foreign() ? -2 : 0;
  const int rc = lfs_mount(&lfs, &lfs_cfg);
  if (rc == 0) {
    mounted = true;
    return storage_foreign() ? -2 : 0;
  }
  if (flash_range_blank(CANOKEY_LFS_OFFSET, CANOKEY_LFS_BLOCKS * FLASH_SECTOR_SIZE)) return 1;
  return -1;
}

int storage_format(void) {
  if (mounted) {
    lfs_unmount(&lfs);
    mounted = false;
  }
  if (lfs_format(&lfs, &lfs_cfg) != 0) return -1;
  if (lfs_mount(&lfs, &lfs_cfg) != 0) return -1;
  mounted = true;
  staging = false;
  return 0;
}

int record_size(uint8_t id) {
  if (!mounted || id >= RECORD_COUNT) return -2;
  char name[3];
  record_name(id, name);
  struct lfs_info info;
  const int rc = lfs_stat(&lfs, name, &info);
  if (rc == LFS_ERR_NOENT) return -1;
  if (rc < 0) return -2;
  return (int)info.size;
}

int record_sizes(uint8_t first, uint32_t *sizes, size_t count) {
  if (!mounted || sizes == NULL) return -2;
  for (size_t i = 0; i < count; ++i) sizes[i] = UINT32_MAX;
  lfs_dir_t dir;
  struct lfs_info info;
  if (lfs_dir_open(&lfs, &dir, "/") < 0) return -2;
  int rc = 0;
  while (lfs_dir_read(&lfs, &dir, &info) > 0) {
    if (info.type != LFS_TYPE_REG) continue;
    if (strcmp(info.name, STAGE_NAME) == 0 || strcmp(info.name, TEMP_NAME) == 0) continue;
    const int id = hex_id(info.name);
    if (id < 0) {
      rc = -2;
      break;
    }
    if ((uint8_t)id >= first) {
      const size_t slot = (uint8_t)id - first;
      if (slot < count) sizes[slot] = info.size;
    }
  }
  lfs_dir_close(&lfs, &dir);
  return rc;
}

int record_read(uint8_t id, uint32_t offset, uint8_t *out, size_t len) {
  if (!mounted || id >= RECORD_COUNT) return -2;
  char name[3];
  record_name(id, name);
  lfs_file_t file;
  int rc = file_open(&file, name, LFS_O_RDONLY);
  if (rc == LFS_ERR_NOENT) return -1;
  if (rc < 0) return -2;
  if (lfs_file_seek(&lfs, &file, (lfs_soff_t)offset, LFS_SEEK_SET) < 0) {
    lfs_file_close(&lfs, &file);
    return -2;
  }
  const lfs_ssize_t n = lfs_file_read(&lfs, &file, out, len);
  lfs_file_close(&lfs, &file);
  return n < 0 ? -2 : (int)n;
}

static int write_named(const char *name, const uint8_t *data, size_t len) {
  lfs_file_t file;
  int rc = file_open(&file, name, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
  if (rc < 0) return rc == LFS_ERR_NOSPC ? -4 : -2;
  const lfs_ssize_t n = lfs_file_write(&lfs, &file, data, len);
  const int closed = lfs_file_close(&lfs, &file);
  if (n < 0 || (size_t)n != len || closed < 0) return (n == LFS_ERR_NOSPC || closed == LFS_ERR_NOSPC) ? -4 : -2;
  return (int)n;
}

int record_replace(uint8_t id, const uint8_t *data, size_t len) {
  if (!mounted || id >= RECORD_COUNT) return -2;
  if (write_named(TEMP_NAME, data, len) < 0) {
    lfs_remove(&lfs, TEMP_NAME);
    return -2;
  }
  char name[3];
  record_name(id, name);
  if (lfs_rename(&lfs, TEMP_NAME, name) < 0) {
    lfs_remove(&lfs, TEMP_NAME);
    return -2;
  }
  return (int)len;
}

int record_replace_at(uint8_t id, uint32_t offset, const uint8_t *data, size_t len) {
  if (!mounted || id >= RECORD_COUNT) return -2;
  char name[3];
  record_name(id, name);
  lfs_file_t file;
  int rc = file_open(&file, name, LFS_O_RDWR);
  if (rc == LFS_ERR_NOENT) rc = file_open(&file, name, LFS_O_RDWR | LFS_O_CREAT);
  if (rc < 0) return -2;
  const lfs_soff_t size = lfs_file_size(&lfs, &file);
  if (size < 0) {
    lfs_file_close(&lfs, &file);
    return -2;
  }
  if ((uint32_t)size < offset) {
    if (lfs_file_seek(&lfs, &file, size, LFS_SEEK_SET) < 0) {
      lfs_file_close(&lfs, &file);
      return -2;
    }
    uint8_t zeros[32] = {0};
    uint32_t gap = offset - (uint32_t)size;
    while (gap) {
      const size_t n = gap < sizeof(zeros) ? gap : sizeof(zeros);
      if (lfs_file_write(&lfs, &file, zeros, n) != (lfs_ssize_t)n) {
        lfs_file_close(&lfs, &file);
        return -2;
      }
      gap -= (uint32_t)n;
    }
  } else if (lfs_file_seek(&lfs, &file, (lfs_soff_t)offset, LFS_SEEK_SET) < 0) {
    lfs_file_close(&lfs, &file);
    return -2;
  }
  const lfs_ssize_t n = lfs_file_write(&lfs, &file, data, len);
  const int closed = lfs_file_close(&lfs, &file);
  if (n < 0 || (size_t)n != len || closed < 0) return -2;
  return (int)len;
}

int record_remove(uint8_t id) {
  if (!mounted || id >= RECORD_COUNT) return -2;
  char name[3];
  record_name(id, name);
  const int rc = lfs_remove(&lfs, name);
  return (rc == 0 || rc == LFS_ERR_NOENT) ? 0 : -2;
}

int record_rename(uint8_t from, uint8_t to) {
  if (!mounted || from >= RECORD_COUNT || to >= RECORD_COUNT) return -2;
  char src[3], dst[3];
  record_name(from, src);
  record_name(to, dst);
  lfs_remove(&lfs, dst);
  return lfs_rename(&lfs, src, dst) == 0 ? 0 : -2;
}

int record_usage(uint32_t *used, uint32_t *total) {
  if (!mounted) return -2;
  const lfs_ssize_t blocks = lfs_fs_size(&lfs);
  if (blocks < 0) return -2;
  *used = (uint32_t)blocks * FLASH_SECTOR_SIZE;
  *total = CANOKEY_LFS_BLOCKS * FLASH_SECTOR_SIZE;
  return 0;
}

int record_stage_begin(void) {
  if (!mounted || staging) return -2;
  lfs_remove(&lfs, STAGE_NAME);
  staging = true;
  return write_named(STAGE_NAME, NULL, 0) < 0 ? -2 : 0;
}

int record_stage_append(const uint8_t *data, size_t len) {
  if (!mounted || !staging) return -2;
  lfs_file_t file;
  if (file_open(&file, STAGE_NAME, LFS_O_WRONLY | LFS_O_APPEND) < 0) return -2;
  const lfs_ssize_t n = lfs_file_write(&lfs, &file, data, len);
  const int closed = lfs_file_close(&lfs, &file);
  return (n < 0 || (size_t)n != len || closed < 0) ? -2 : 0;
}

int record_stage_commit(uint8_t id) {
  if (!mounted || !staging || id >= RECORD_COUNT) return -2;
  char name[3];
  record_name(id, name);
  if (lfs_rename(&lfs, STAGE_NAME, name) < 0) return -2;
  staging = false;
  return 0;
}

void record_stage_abort(void) {
  if (mounted) lfs_remove(&lfs, STAGE_NAME);
  staging = false;
}
