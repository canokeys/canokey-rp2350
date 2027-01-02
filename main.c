/* SPDX-License-Identifier: Apache-2.0 */
#include "flash.h"
#include "pico/stdlib.h"
#include "port.h"

#define STACK_SIZE (64 * 1024)

_Noreturn void ck_rp2350_main(void);

static uint8_t stack[STACK_SIZE] __attribute__((aligned(8)));

static _Noreturn __attribute__((used)) void canokey_main(void) {
  stdio_init_all();
  board_led_init();
  flash_config_load();
  board_init();
  ck_rp2350_main();
}

int main(void) {
  __asm volatile("msr msplim, %2\n"
                 "msr msp, %0\n"
                 "msr msplim, %1\n"
                 "b canokey_main\n"
                 :
                 : "r"(stack + STACK_SIZE), "r"(stack), "r"(0)
                 : "memory");
  __builtin_unreachable();
}
