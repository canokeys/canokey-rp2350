/* SPDX-License-Identifier: Apache-2.0 */
#ifndef CANOKEY_RP2350_PORT_H
#define CANOKEY_RP2350_PORT_H

#include <stddef.h>
#include <stdint.h>

#define PLATFORM_CONFIG_PAGE_SIZE 512u

void board_led_init(void);
void board_init(void);
_Noreturn void board_fail(void);
_Noreturn void board_fail_code(unsigned code);

void rng_init(void);
void random_buffer(uint8_t *buf, size_t len);
uint32_t random32(void);

int storage_mount(void);
int storage_format(void);
int storage_foreign(void);
int board_provision_attestation(void);

int platform_config_page_read(size_t off, void *buf, size_t len);
int platform_config_page_write(const void *page, size_t len);

int record_size(uint8_t id);
int record_sizes(uint8_t first, uint32_t *sizes, size_t count);
int record_read(uint8_t id, uint32_t offset, uint8_t *out, size_t len);
int record_replace(uint8_t id, const uint8_t *data, size_t len);
int record_replace_at(uint8_t id, uint32_t offset, const uint8_t *data, size_t len);
int record_remove(uint8_t id);
int record_rename(uint8_t from, uint8_t to);
int record_usage(uint32_t *used, uint32_t *total);
int record_stage_begin(void);
int record_stage_append(const uint8_t *data, size_t len);
int record_stage_commit(uint8_t id);
void record_stage_abort(void);

uint32_t board_now(void);
uint32_t board_uptime_ms(void);
uint8_t board_touched(void);
void board_sample_presence(void);
void board_led(uint8_t on);
void board_wink(void);
void board_configuration_changed(uint32_t flags);
void board_serial(uint8_t out[4]);
size_t board_information(uint8_t kind, uint8_t *out, size_t capacity);

#endif
