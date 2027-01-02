/* SPDX-License-Identifier: Apache-2.0 */
#include <string.h>

#include "flash.h"
#include "hardware/flash.h"
#include "hardware/regs/addressmap.h"
#include "hardware/sync.h"

void flash_read(uint32_t offset, void *buf, size_t len) {
  const uint32_t irq = save_and_disable_interrupts();
  memcpy(buf, (const void *)(XIP_NOCACHE_NOALLOC_BASE + offset), len);
  restore_interrupts(irq);
}

void flash_erase(uint32_t offset) {
  const uint32_t irq = save_and_disable_interrupts();
  flash_range_erase(offset, FLASH_SECTOR_SIZE);
  restore_interrupts(irq);
}

void flash_program(uint32_t offset, const uint8_t *data, size_t len) {
  const uint32_t irq = save_and_disable_interrupts();
  flash_range_program(offset, data, len);
  restore_interrupts(irq);
}

void flash_rewrite_sector(uint32_t offset, const uint8_t *data, size_t len) {
  flash_erase(offset);
  flash_program(offset, data, len);
}

uint32_t flash_lock(void) { return save_and_disable_interrupts(); }

void flash_unlock(uint32_t state) { restore_interrupts(state); }

int flash_range_blank(uint32_t offset, uint32_t len) {
  uint8_t buf[256];
  for (uint32_t done = 0; done < len; done += sizeof(buf)) {
    const size_t n = (len - done) < sizeof(buf) ? (len - done) : sizeof(buf);
    flash_read(offset + done, buf, n);
    for (size_t i = 0; i < n; ++i) {
      if (buf[i] != 0xFF) return 0;
    }
  }
  return 1;
}
