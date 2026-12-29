/* Sets up the two USB serial ports, and implements the log's. This takes the place of
 * the core's SerialUSB.cpp, which knows only one port. The Makefile builds TinyUSB's
 * serial driver for two. */
#include "usb_serial.h"
#include "config.h"
#include <CoreMutex.h>
#include <USB.h>
#include <tusb.h>
#include <hardware/irq.h>
#include <hardware/resets.h>
#include <pico/bootrom.h>

#define CMD_SIZE       8
#define PACKET_SIZE    64
#define LOG_WAIT_MS    20             // for a host that reads slowly; then lines are lost

static struct PortDesc { const char *name; uint8_t str, epCmd, epOut, epIn; } s_ports[] = {
  { DEVICE_NAME " log",    0, 0, 0, 0 },     // USB_LOG
  { DEVICE_NAME " target", 0, 0, 0, 0 },     // USB_TARGET
};

static void describe(int itf, uint8_t *dst, int len, void *param) {
  const PortDesc *p = (const PortDesc *)param;
  const uint8_t d[TUD_CDC_DESC_LEN] = {
    TUD_CDC_DESCRIPTOR((uint8_t)itf, p->str, p->epCmd, CMD_SIZE, p->epOut, p->epIn, PACKET_SIZE)
  };
  memcpy(dst, d, len);
}

SerialUSB Serial;
SerialUSB::SerialUSB() {}

void SerialUSB::begin(unsigned long) {        // the core calls this before setup()
  if (_running) return;
  USB.disconnect();
  int order = 1;
  for (PortDesc &p : s_ports) {
    p.str   = USB.registerString(p.name);
    p.epCmd = USB.registerEndpointIn();
    p.epOut = USB.registerEndpointOut();
    p.epIn  = USB.registerEndpointIn();
    USB.registerInterface(2, describe, &p, TUD_CDC_DESC_LEN, order++, 0);
  }
  USB.connect();
  _running = true;
}
void SerialUSB::end() {}

int SerialUSB::available() {
  CoreMutex m(&USB.mutex, false);
  tud_task();
  return tud_cdc_n_available(USB_LOG);
}
int SerialUSB::peek() {
  CoreMutex m(&USB.mutex, false);
  uint8_t c;
  return tud_cdc_n_peek(USB_LOG, &c) ? c : -1;
}
int SerialUSB::read() {
  CoreMutex m(&USB.mutex, false);
  uint8_t c;
  return tud_cdc_n_read(USB_LOG, &c, 1) ? c : -1;
}
int SerialUSB::availableForWrite() {
  CoreMutex m(&USB.mutex, false);
  return tud_cdc_n_write_available(USB_LOG);
}
void SerialUSB::flush() {
  CoreMutex m(&USB.mutex, false);
  tud_cdc_n_write_flush(USB_LOG);
  tud_task();
}
size_t SerialUSB::write(uint8_t c) { return write(&c, 1); }

size_t SerialUSB::write(const uint8_t *buf, size_t len) {
  CoreMutex m(&USB.mutex, false);
  size_t done = 0;
  const uint32_t start = millis();
  while (done < len && tud_cdc_n_connected(USB_LOG) && millis() - start < LOG_WAIT_MS) {
    const uint32_t room = tud_cdc_n_write_available(USB_LOG);
    done += tud_cdc_n_write(USB_LOG, buf + done, min(room, (uint32_t)(len - done)));
    tud_cdc_n_write_flush(USB_LOG);
    tud_task();
  }
  return done;
}

SerialUSB::operator bool() {
  CoreMutex m(&USB.mutex, false);
  return tud_cdc_n_connected(USB_LOG);
}

/* Opening and closing the log at 1200 baud restarts the board into BOOT mode, as on
 * other Arduino boards. The target's port must not do that: 1200 is a real speed there. */
void SerialUSB::checkSerialReset() {
  if (_ss.bps != 1200 || _ss.dtr) return;
  irq_set_enabled(USBCTRL_IRQ, false);
  reset_block(RESETS_RESET_USBCTRL_BITS);
  unreset_block(RESETS_RESET_USBCTRL_BITS);
  busy_wait_ms(3);                            // the host notices that it's gone
  reset_usb_boot(0, 0);
}
void SerialUSB::tud_cdc_line_state_cb(uint8_t, bool dtr, bool rts) {
  _ss.dtr = dtr;
  _ss.rts = rts;
  checkSerialReset();
}
void SerialUSB::tud_cdc_line_coding_cb(uint8_t, const void *coding) {
  _ss.bps = ((const cdc_line_coding_t *)coding)->bit_rate;
  checkSerialReset();
}
