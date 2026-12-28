#pragma once
#include <Arduino.h>

/* The board's two USB serial ports, in the order that the host lists them. */
#define USB_TARGET 0      // a USB serial adapter for the target (usb_target.cpp)
#define USB_LOG    1      // the log, `Serial` (usb_ports.cpp)

void usbLoop();
bool usbActive();         // a program on the USB host is using the target
