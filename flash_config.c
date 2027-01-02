/* SPDX-License-Identifier: Apache-2.0 */
#include <crc.h>
#include <stddef.h>
#include <string.h>

#include "flash.h"
#include "flash_layout.h"
#include "port.h"

#define SLOT_MAGIC 0x32474643u
#define SLOT_COUNT CANOKEY_CONFIG_SECTORS
#define SLOT_SIZE 768u

typedef struct {
  uint8_t page[PLATFORM_CONFIG_PAGE_SIZE];
  uint32_t sequence;
  uint32_t magic;
  uint32_t crc;
  uint8_t padding[SLOT_SIZE - PLATFORM_CONFIG_PAGE_SIZE - 12u];
} slot_t;

_Static_assert(sizeof(slot_t) == SLOT_SIZE, "unexpected slot layout");

static uint8_t current_page[PLATFORM_CONFIG_PAGE_SIZE];
static uint32_t current_sequence;
static int current_slot = -1;
static int loaded;
static slot_t scratch;

static uint32_t slot_offset(int slot) { return CANOKEY_CONFIG_OFFSET + (uint32_t)slot * CANOKEY_SECTOR_SIZE; }

static uint32_t slot_crc(const slot_t *slot) { return crc32_update(CRC32_INIT, slot, offsetof(slot_t, crc)); }

void flash_config_load(void) {
  current_slot = -1;
  current_sequence = 0;
  memset(current_page, 0xFF, sizeof(current_page));
  for (int i = 0; i < (int)SLOT_COUNT; ++i) {
    flash_read(slot_offset(i), &scratch, sizeof(scratch));
    if (scratch.magic != SLOT_MAGIC || scratch.crc != slot_crc(&scratch)) continue;
    if (current_slot >= 0 && (int32_t)(scratch.sequence - current_sequence) <= 0) continue;
    current_slot = i;
    current_sequence = scratch.sequence;
    memcpy(current_page, scratch.page, sizeof(current_page));
  }
  loaded = 1;
}

int platform_config_page_read(size_t off, void *buf, size_t len) {
  if (off > PLATFORM_CONFIG_PAGE_SIZE || len > PLATFORM_CONFIG_PAGE_SIZE - off) return -1;
  if (!loaded) flash_config_load();
  const uint32_t state = flash_lock();
  memcpy(buf, current_page + off, len);
  flash_unlock(state);
  return 0;
}

int platform_config_page_write(const void *page, size_t len) {
  if (page == NULL || len != PLATFORM_CONFIG_PAGE_SIZE) return -1;
  if (!loaded) flash_config_load();

  const int target = current_slot == 0 ? 1 : 0;
  const uint32_t sequence = current_sequence + 1u;
  memset(&scratch, 0xFF, sizeof(scratch));
  memcpy(scratch.page, page, len);
  scratch.sequence = sequence;
  scratch.magic = SLOT_MAGIC;
  scratch.crc = slot_crc(&scratch);
  const uint32_t crc = scratch.crc;
  flash_rewrite_sector(slot_offset(target), (const uint8_t *)&scratch, sizeof(scratch));

  flash_read(slot_offset(target), &scratch, sizeof(scratch));
  if (scratch.crc != crc || slot_crc(&scratch) != crc) return -1;

  const uint32_t state = flash_lock();
  memcpy(current_page, scratch.page, sizeof(current_page));
  current_slot = target;
  current_sequence = sequence;
  flash_unlock(state);
  return 0;
}
