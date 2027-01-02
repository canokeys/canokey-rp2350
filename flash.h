/* SPDX-License-Identifier: Apache-2.0 */
#ifndef CANOKEY_RP2350_FLASH_H
#define CANOKEY_RP2350_FLASH_H

#include <stddef.h>
#include <stdint.h>

void flash_read(uint32_t offset, void *buf, size_t len);
void flash_erase(uint32_t offset);
void flash_program(uint32_t offset, const uint8_t *data, size_t len);
/* Erase the sector at offset, then program len bytes. */
void flash_rewrite_sector(uint32_t offset, const uint8_t *data, size_t len);
uint32_t flash_lock(void);
void flash_unlock(uint32_t state);
int flash_range_blank(uint32_t offset, uint32_t len);

void flash_config_load(void);

#endif
