/* SPDX-License-Identifier: Apache-2.0 */
#include <psa/crypto.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/io_qspi.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico/sha256.h"
#include "pico/time.h"
#include "pico/unique_id.h"
#include "port.h"
#if defined(PICO_DEFAULT_WS2812_PIN)
#include "ws2812.pio.h"
#endif

#define TICK_MS 10
#define LED_REFRESH_TICKS 50u
#define LED_COLOR 0x00002000u
#define WINK_MS 1000u
#define WINK_INTERVAL_MS 50u
#define CONFIG_LED (1u << 2)

static volatile bool led_lit;
static volatile bool button_down;
static uint32_t wink_started;
static bool wink_active;
static uint32_t settings = CONFIG_LED;

static struct {
  uint8_t history;
  bool pressed;
} touch;

static int timeout_alarm = -1;
static repeating_timer_t tick_timer;
static bool led_ready;
static bool timer_ready;

uint32_t board_now(void) { return to_ms_since_boot(get_absolute_time()); }

uint32_t ck_platform_now(void) { return board_now(); }

uint32_t board_uptime_ms(void) {
  const uint64_t ms = to_us_since_boot(get_absolute_time()) / 1000u;
  return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

uint32_t ck_platform_uptime_ms(void) { return board_uptime_ms(); }

void ck_device_delay(int milliseconds) {
  if (milliseconds > 0) busy_wait_ms((uint32_t)milliseconds);
}

#if defined(PICO_DEFAULT_WS2812_PIN)
static PIO led_pio;
static uint led_sm;

static void led_hw_init(void) {
  uint offset;
  hard_assert(pio_claim_free_sm_and_add_program_for_gpio_range(&ws2812_program, &led_pio, &led_sm, &offset,
                                                               PICO_DEFAULT_WS2812_PIN, 1, true));
  ws2812_program_init(led_pio, led_sm, offset, PICO_DEFAULT_WS2812_PIN, 800000);
}

static void led_hw_write(bool lit) {
  if (!pio_sm_is_tx_fifo_full(led_pio, led_sm)) pio_sm_put(led_pio, led_sm, lit ? LED_COLOR : 0);
}
#elif defined(PICO_DEFAULT_LED_PIN)
static void led_hw_init(void) {
  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
}

static void led_hw_write(bool lit) { gpio_put(PICO_DEFAULT_LED_PIN, lit); }
#else
static void led_hw_init(void) {}
static void led_hw_write(bool lit) { (void)lit; }
#endif

static bool __no_inline_not_in_flash_func(bootsel_pressed)(void) {
  const uint cs_index = 1;
  const uint32_t irq = save_and_disable_interrupts();
  hw_write_masked(&io_qspi_hw->io[cs_index].ctrl, GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                  IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
  for (volatile int i = 0; i < 1000; ++i) {
  }
  const bool pressed = !(sio_hw->gpio_hi_in & SIO_GPIO_HI_IN_QSPI_CSN_BITS);
  hw_write_masked(&io_qspi_hw->io[cs_index].ctrl, GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                  IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
  restore_interrupts(irq);
  return pressed;
}

static bool button_pressed(void) {
#ifdef CANOKEY_TOUCH_GPIO
  if (gpio_get(CANOKEY_TOUCH_GPIO) == CANOKEY_TOUCH_ACTIVE_HIGH) return true;
#endif
  return bootsel_pressed();
}

void board_sample_presence(void) {
  touch.history = (uint8_t)((touch.history << 1) | button_pressed()) & 3u;
  if (!touch.pressed && touch.history == 3u) touch.pressed = true;
  if (touch.pressed && touch.history == 0u) touch.pressed = false;
  button_down = touch.pressed;
  if (wink_active) {
    const uint32_t elapsed = board_now() - wink_started;
    if (elapsed >= WINK_MS) {
      wink_active = false;
      led_lit = (settings & CONFIG_LED) != 0;
    } else {
      led_lit = ((elapsed / WINK_INTERVAL_MS) % 2u) == 0u;
    }
  }
}

uint8_t board_touched(void) { return button_down ? 1 : 0; }

uint8_t ck_platform_touched(void) { return board_touched(); }

void board_led(uint8_t on) {
  if (!wink_active) led_lit = on != 0;
}

void ck_platform_led(uint8_t on) { board_led(on); }

void board_wink(void) {
  wink_started = board_now();
  wink_active = true;
}

void board_configuration_changed(uint32_t flags) {
  settings = flags;
  if (!wink_active) led_lit = (flags & CONFIG_LED) != 0;
}

void board_serial(uint8_t out[4]) {
  pico_unique_board_id_t id;
  sha256_result_t digest;
  pico_sha256_state_t state;
  pico_get_unique_board_id(&id);
  hard_assert(pico_sha256_start_blocking(&state, SHA256_BIG_ENDIAN, false) == PICO_OK);
  pico_sha256_update_blocking(&state, id.id, sizeof(id.id));
  pico_sha256_finish(&state, &digest);
  memcpy(out, digest.bytes, 4);
}

size_t board_information(uint8_t kind, uint8_t *out, size_t capacity) {
  const uint8_t *bytes = NULL;
  size_t len = 0;
  uint8_t chip[13] = {0};
  switch (kind) {
  case 0:
    bytes = (const uint8_t *)"4.0.0";
    len = 5;
    break;
  case 1:
    bytes = (const uint8_t *)"CanoKey RP2350";
    len = 14;
    break;
  case 2:
    bytes = (const uint8_t *)"rust";
    len = 4;
    break;
  default: {
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    memcpy(chip, id.id, sizeof(id.id) < sizeof(chip) ? sizeof(id.id) : sizeof(chip));
    bytes = chip;
    len = sizeof(chip);
    break;
  }
  }
  if (len > capacity) len = capacity;
  memcpy(out, bytes, len);
  return len;
}

extern void ck_timer_irq(void);

static void timeout_fired(uint alarm) {
  (void)alarm;
  ck_timer_irq();
}

void ck_timer_arm(uint16_t milliseconds) {
  hardware_alarm_cancel((uint)timeout_alarm);
  if (milliseconds == 0) return;
  while (hardware_alarm_set_target((uint)timeout_alarm, make_timeout_time_ms(milliseconds))) tight_loop_contents();
}

static bool tick(repeating_timer_t *timer) {
  (void)timer;
  static bool shown;
  static uint32_t ticks;
  board_sample_presence();
  const bool lit = led_lit;
  if (lit != shown || ++ticks >= LED_REFRESH_TICKS) {
    ticks = 0;
    shown = lit;
    led_hw_write(lit);
  }
  return true;
}

void board_led_init(void) {
  if (led_ready) return;
  led_hw_init();
  led_ready = true;
}

void board_init(void) {
  board_led_init();
#ifdef CANOKEY_TOUCH_GPIO
  gpio_init(CANOKEY_TOUCH_GPIO);
  gpio_set_dir(CANOKEY_TOUCH_GPIO, GPIO_IN);
  if (CANOKEY_TOUCH_ACTIVE_HIGH)
    gpio_disable_pulls(CANOKEY_TOUCH_GPIO);
  else
    gpio_pull_up(CANOKEY_TOUCH_GPIO);
#endif
  timeout_alarm = hardware_alarm_claim_unused(true);
  hardware_alarm_set_callback((uint)timeout_alarm, timeout_fired);
  hard_assert(add_repeating_timer_ms(-TICK_MS, tick, NULL, &tick_timer));
  timer_ready = true;
}

_Noreturn void board_fail_code(unsigned code) {
  board_led_init();
  if (timer_ready) cancel_repeating_timer(&tick_timer);
  if (code == 0) code = 1;
  for (;;) {
    for (unsigned i = 0; i < code; ++i) {
      led_hw_write(true);
      busy_wait_ms(200);
      led_hw_write(false);
      busy_wait_ms(200);
    }
    busy_wait_ms(1500);
  }
}

_Noreturn void board_fail(void) { board_fail_code(1); }

void ck_board_prepare(void) {
  board_led_init();
  rng_init();
  psa_crypto_init();
}

void ck_board_clock(uint8_t mode) { (void)mode; }

uint8_t ck_board_usb_ready(void) { return 1; }

uint32_t ck_board_crypto_check(uint8_t which) {
  (void)which;
  return 0;
}

void ck_board_stack_paint(void) {}

void ck_board_stack_report(void) {}
