/* SPDX-License-Identifier: Apache-2.0 */
#include <string.h>

#include "hardware/irq.h"
#include "hardware/resets.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/usb_dpram.h"
#include "hardware/sync.h"
#include "pico/platform.h"
#include "pico/time.h"

#define EP_COUNT 4u
#define DIR_OUT 0u
#define DIR_IN 1u

#define usb_hw_set ((usb_hw_t *)hw_set_alias_untyped(usb_hw))
#define usb_hw_clear ((usb_hw_t *)hw_clear_alias_untyped(usb_hw))

typedef struct {
  uint8_t *dpram;
  uint16_t mps;
  uint8_t next_pid;
  bool armed;
  bool stalled;
  uint16_t armed_len;
} endpoint_t;

static endpoint_t endpoints[EP_COUNT][2];
static uint8_t pending_address;
static uint8_t rx_packet[64];
static bool started;
// EP0 IN and OUT share one DPRAM buffer. The working C stack arms the first
// control IN packet alone, and only prepares EP0 OUT after that packet
// completes. Arming OUT while the first IN is still waiting can keep the
// shared buffer from being transmitted.
static bool ep0_out_pending;

extern void ck_usb_bus_reset(void);
extern void ck_usb_suspend(void);
extern void ck_usb_resume(void);
extern void ck_usb_setup(const uint8_t *bytes, uint16_t length);
extern void ck_usb_in(uint8_t endpoint);
extern uint8_t ck_usb_out(uint8_t endpoint, const uint8_t *bytes, uint16_t length);

void ck_usb_dcd_open(uint8_t endpoint);

static uint32_t ep_bit(uint8_t num, uint8_t dir) { return 1u << (num * 2u + (dir == DIR_IN ? 0u : 1u)); }

static io_rw_32 *buf_ctrl_reg(uint8_t num, uint8_t dir) {
  return dir == DIR_IN ? &usb_dpram->ep_buf_ctrl[num].in : &usb_dpram->ep_buf_ctrl[num].out;
}

static void __not_in_flash_func(dpram_write)(uint8_t *dst, const uint8_t *src, size_t len) {
  volatile uint8_t *d = dst;
  while (len--) *d++ = *src++;
}

static void __not_in_flash_func(dpram_read)(uint8_t *dst, const uint8_t *src, size_t len) {
  const volatile uint8_t *s = src;
  while (len--) *dst++ = *s++;
}

static void __not_in_flash_func(buf_ctrl_arm)(io_rw_32 *reg, uint32_t value) {
  *reg = value;
  busy_wait_at_least_cycles(12);
  *reg = value | USB_BUF_CTRL_AVAIL;
}

static void __not_in_flash_func(ep_abort)(uint8_t num, uint8_t dir) {
  const uint32_t mask = ep_bit(num, dir);
  if (endpoints[num][dir].armed) {
    usb_hw_set->abort = mask;
    while ((usb_hw->abort_done & mask) != mask) tight_loop_contents();
  }
  *buf_ctrl_reg(num, dir) = 0;
  usb_hw_clear->abort_done = mask;
  usb_hw_clear->abort = mask;
  usb_hw_clear->buf_status = mask;
  endpoints[num][dir].armed = false;
}

static uint16_t endpoint_mps(uint8_t num) {
  if (num == 0) return 16;
  if (num == 1) return 8;
  return 64;
}

static void __not_in_flash_func(arm_out_packet)(uint8_t num) {
  endpoint_t *ep = &endpoints[num][DIR_OUT];
  ep->armed = true;
  buf_ctrl_arm(buf_ctrl_reg(num, DIR_OUT), ep->mps | (ep->next_pid ? USB_BUF_CTRL_DATA1_PID : USB_BUF_CTRL_DATA0_PID));
}

static void __not_in_flash_func(handle_in_complete)(uint8_t num) {
  endpoint_t *ep = &endpoints[num][DIR_IN];
  ep->armed = false;
  ep->next_pid ^= 1u;
  if (num == 0 && pending_address) {
    usb_hw->dev_addr_ctrl = pending_address;
    pending_address = 0;
  }
  ck_usb_in(num == 0 ? 0x80 : (uint8_t)(0x80 | num));
  // Keep a deferred status/OUT armed only after EP0 IN is idle again. The
  // next control IN packet reuses the shared EP0 buffer.
  if (num == 0 && ep0_out_pending && !endpoints[0][DIR_IN].armed && !endpoints[0][DIR_OUT].armed &&
      !endpoints[0][DIR_OUT].stalled) {
    ep0_out_pending = false;
    arm_out_packet(0);
  }
}

static void __not_in_flash_func(handle_out_complete)(uint8_t num) {
  endpoint_t *ep = &endpoints[num][DIR_OUT];
  const uint16_t received = *buf_ctrl_reg(num, DIR_OUT) & USB_BUF_CTRL_LEN_MASK;
  ep->armed = false;
  ep->next_pid ^= 1u;
  const uint16_t n = received > ep->mps ? ep->mps : received;
  if (n) dpram_read(rx_packet, ep->dpram, n);
  if (ck_usb_out(num, rx_packet, n) != 0 && !ep->armed && !ep->stalled) {
    // The Rust stack rearms through ck_usb_dcd_receive when it wants more data.
  }
}

static void __not_in_flash_func(handle_buffers)(void) {
  uint32_t status;
  while ((status = usb_hw->buf_status) != 0) {
    for (uint8_t i = 0; i < EP_COUNT * 2u; ++i) {
      const uint32_t mask = 1u << i;
      if (!(status & mask)) continue;
      usb_hw_clear->buf_status = mask;
      if (i & 1u)
        handle_out_complete(i / 2u);
      else
        handle_in_complete(i / 2u);
    }
    usb_hw_clear->buf_status = status & ~((1u << (EP_COUNT * 2u)) - 1u);
  }
}

static void __not_in_flash_func(handle_setup)(void) {
  uint8_t setup[8];
  dpram_read(setup, (const uint8_t *)usb_dpram->setup_packet, sizeof(setup));
  ep_abort(0, DIR_IN);
  ep_abort(0, DIR_OUT);
  for (uint8_t dir = 0; dir < 2; ++dir) {
    endpoints[0][dir].next_pid = 1;
    endpoints[0][dir].stalled = false;
  }
  pending_address = 0;
  ep0_out_pending = false;
  ck_usb_setup(setup, sizeof(setup));
}

static void reset_endpoint(uint8_t num, uint8_t dir) {
  endpoint_t *ep = &endpoints[num][dir];
  ep_abort(num, dir);
  ep->stalled = false;
}

static void __not_in_flash_func(handle_bus_reset)(void) {
  usb_hw->dev_addr_ctrl = 0;
  pending_address = 0;
  ep0_out_pending = false;
  for (uint8_t num = 0; num < EP_COUNT; ++num) {
    reset_endpoint(num, DIR_IN);
    reset_endpoint(num, DIR_OUT);
    endpoints[num][DIR_IN].next_pid = 0;
    endpoints[num][DIR_OUT].next_pid = 0;
    if (num) {
      usb_dpram->ep_ctrl[num - 1].in = 0;
      usb_dpram->ep_ctrl[num - 1].out = 0;
    }
  }
  usb_hw_clear->buf_status = 0xffffffffu;
  ck_usb_bus_reset();
  // Match the C LL reset: EP0 must be open again before the first SETUP.
  ck_usb_dcd_open(0);
  ck_usb_dcd_open(0x80);
}

static void __not_in_flash_func(usb_irq)(void) {
  // Rust USB callbacks require the platform IRQ mask.
  const uint32_t irq = save_and_disable_interrupts();
  const uint32_t ints = usb_hw->ints;
  if (ints & USB_INTS_BUS_RESET_BITS) {
    usb_hw_clear->sie_status = USB_SIE_STATUS_BUS_RESET_BITS;
    handle_bus_reset();
  }
  if (ints & USB_INTS_BUFF_STATUS_BITS) handle_buffers();
  if (ints & USB_INTS_SETUP_REQ_BITS) {
    usb_hw_clear->sie_status = USB_SIE_STATUS_SETUP_REC_BITS;
    handle_setup();
  }
#ifdef USB_INTS_DEV_SUSPEND_BITS
  if (ints & USB_INTS_DEV_SUSPEND_BITS) {
    usb_hw_clear->sie_status = USB_SIE_STATUS_SUSPENDED_BITS;
    ck_usb_suspend();
  }
#endif
#ifdef USB_INTS_DEV_RESUME_FROM_HOST_BITS
  if (ints & USB_INTS_DEV_RESUME_FROM_HOST_BITS) {
    usb_hw_clear->sie_status = USB_SIE_STATUS_RESUME_BITS;
    ck_usb_resume();
  }
#endif
  restore_interrupts(irq);
}

uint32_t ck_usb_dcd_lock(void) { return save_and_disable_interrupts(); }

void ck_usb_dcd_unlock(uint32_t mask) { restore_interrupts(mask); }

void ck_usb_dcd_start(void) {
  if (started) return;
  reset_block_mask(RESETS_RESET_USBCTRL_BITS);
  unreset_block_mask_wait_blocking(RESETS_RESET_USBCTRL_BITS);
  volatile uint32_t *dpram = (volatile uint32_t *)usb_dpram;
  for (size_t i = 0; i < sizeof(*usb_dpram) / sizeof(*dpram); ++i) dpram[i] = 0;

  memset(endpoints, 0, sizeof(endpoints));
  pending_address = 0;
  ep0_out_pending = false;
  endpoints[0][DIR_IN].dpram = usb_dpram->ep0_buf_a;
  endpoints[0][DIR_OUT].dpram = usb_dpram->ep0_buf_a;
  endpoints[0][DIR_IN].mps = 16;
  endpoints[0][DIR_OUT].mps = 16;
  for (uint8_t num = 1; num < EP_COUNT; ++num) {
    for (uint8_t dir = 0; dir < 2; ++dir) {
      endpoints[num][dir].dpram = usb_dpram->epx_data + ((num - 1u) * 2u + dir) * 64u;
      endpoints[num][dir].mps = endpoint_mps(num);
    }
  }

  usb_hw->muxing = USB_USB_MUXING_TO_PHY_BITS | USB_USB_MUXING_SOFTCON_BITS;
  usb_hw->pwr = USB_USB_PWR_VBUS_DETECT_BITS | USB_USB_PWR_VBUS_DETECT_OVERRIDE_EN_BITS;
  usb_hw->main_ctrl = USB_MAIN_CTRL_CONTROLLER_EN_BITS;
  usb_hw->sie_ctrl = USB_SIE_CTRL_EP0_INT_1BUF_BITS;
  usb_hw->inte = USB_INTS_BUFF_STATUS_BITS | USB_INTS_BUS_RESET_BITS | USB_INTS_SETUP_REQ_BITS;
#ifdef USB_INTS_DEV_SUSPEND_BITS
  usb_hw->inte |= USB_INTS_DEV_SUSPEND_BITS;
#endif
#ifdef USB_INTS_DEV_RESUME_FROM_HOST_BITS
  usb_hw->inte |= USB_INTS_DEV_RESUME_FROM_HOST_BITS;
#endif
  irq_set_exclusive_handler(USBCTRL_IRQ, usb_irq);
  started = true;
}

void ck_usb_dcd_enable_irq(void) {
  irq_set_enabled(USBCTRL_IRQ, true);
  usb_hw_set->sie_ctrl = USB_SIE_CTRL_PULLUP_EN_BITS;
}

void ck_usb_dcd_stop(void) {
  usb_hw_clear->sie_ctrl = USB_SIE_CTRL_PULLUP_EN_BITS;
  irq_set_enabled(USBCTRL_IRQ, false);
}

void ck_usb_dcd_open(uint8_t endpoint) {
  const uint8_t num = endpoint & 0x7F;
  const uint8_t dir = (endpoint & 0x80) ? DIR_IN : DIR_OUT;
  if (num >= EP_COUNT) return;
  reset_endpoint(num, dir);
  endpoints[num][dir].mps = endpoint_mps(num);
  // Data endpoints restart at DATA0. EP0 keeps the SETUP DATA1 toggle:
  // the Rust stack reopens EP0 on every SETUP, after this driver has
  // already selected DATA1 for the following data or status stage.
  if (num) {
    endpoints[num][dir].next_pid = 0;
    const uint32_t offset = (uint32_t)(endpoints[num][dir].dpram - (uint8_t *)usb_dpram);
    const uint32_t type = num == 3 ? 2u : 3u;
    const uint32_t ctrl =
        EP_CTRL_ENABLE_BITS | EP_CTRL_INTERRUPT_PER_BUFFER | (type << EP_CTRL_BUFFER_TYPE_LSB) | offset;
    if (dir == DIR_IN)
      usb_dpram->ep_ctrl[num - 1].in = ctrl;
    else
      usb_dpram->ep_ctrl[num - 1].out = ctrl;
  }
}

void ck_usb_dcd_close(uint8_t endpoint) {
  const uint8_t num = endpoint & 0x7F;
  const uint8_t dir = (endpoint & 0x80) ? DIR_IN : DIR_OUT;
  if (num >= EP_COUNT) return;
  reset_endpoint(num, dir);
  if (num) {
    if (dir == DIR_IN)
      usb_dpram->ep_ctrl[num - 1].in = 0;
    else
      usb_dpram->ep_ctrl[num - 1].out = 0;
  }
}

void ck_usb_dcd_stall(uint8_t endpoint, uint8_t halt) {
  const uint8_t num = endpoint & 0x7F;
  const uint8_t dir = (endpoint & 0x80) ? DIR_IN : DIR_OUT;
  if (num >= EP_COUNT) return;
  endpoint_t *ep = &endpoints[num][dir];
  if (num == 0 && dir == DIR_OUT) ep0_out_pending = false;
  if (halt) {
    if (ep->armed) ep_abort(num, dir);
    ep->stalled = true;
    if (num == 0) usb_hw_set->ep_stall_arm = dir == DIR_IN ? USB_EP_STALL_ARM_EP0_IN_BITS : USB_EP_STALL_ARM_EP0_OUT_BITS;
    *buf_ctrl_reg(num, dir) = USB_BUF_CTRL_STALL;
  } else {
    ep_abort(num, dir);
    ep->stalled = false;
    ep->next_pid = 0;
  }
}

void ck_usb_dcd_address(uint8_t address) { pending_address = address; }

void ck_usb_dcd_receive(uint8_t endpoint) {
  const uint8_t num = endpoint & 0x7F;
  if (num >= EP_COUNT) return;
  endpoint_t *ep = &endpoints[num][DIR_OUT];
  if (ep->stalled || ep->armed) return;
  if (num == 0 && endpoints[0][DIR_IN].armed) {
    ep0_out_pending = true;
    return;
  }
  if (num == 0) ep0_out_pending = false;
  arm_out_packet(num);
}

uint8_t ck_usb_dcd_write(uint8_t endpoint, const uint8_t *bytes, uint16_t length) {
  const uint8_t num = endpoint & 0x7F;
  if (num >= EP_COUNT) return 0;
  endpoint_t *ep = &endpoints[num][DIR_IN];
  if (ep->armed || ep->stalled || length > ep->mps) return 0;
  if (length && bytes) dpram_write(ep->dpram, bytes, length);
  ep->armed = true;
  ep->armed_len = length;
  buf_ctrl_arm(buf_ctrl_reg(num, DIR_IN),
               length | USB_BUF_CTRL_FULL | (ep->next_pid ? USB_BUF_CTRL_DATA1_PID : USB_BUF_CTRL_DATA0_PID));
  return 1;
}

void ck_usb_dcd_ready(uint8_t ready) { (void)ready; }
