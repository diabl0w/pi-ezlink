#pragma once
#include <Arduino.h>

/* The board's two USB serial ports, in the order that the host lists them. */
#define USB_LOG    0      // the log, `Serial` (usb_ports.cpp)
#define USB_TARGET 1      // a USB serial adapter for the target (usb_target.cpp)

void usbLoop();
bool usbActive();         // a program on the USB host is using the target
