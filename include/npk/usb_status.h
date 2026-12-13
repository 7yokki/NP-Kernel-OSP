#ifndef NPK_USB_STATUS_H
#define NPK_USB_STATUS_H

#include "types.h"

/*
 * USB bring-up status board, active only when built with USB_DEBUG=1.
 *
 * It draws a fixed set of lines on the GOP framebuffer instead of the shell:
 *   H0/H1  xHCI BIOS ownership handoff (H1 = OS owns the controller)
 *   P1     xHCI root port(s) seen connected
 *   C##    device class of enumerated devices (09 hub, 03 HID, 00 composite)
 *   I##    class/subclass/protocol of the last interface registered
 *   KB     usb_hid_keyboard bound to a boot keyboard interface
 *   E0     controller init step (1 regs, 2 DMA, 3 scratchpad, 4 rings, 5 run);
 *          shows "FAILED at step N" when init stops
 *   E1     Enable Slot result: ok slot N, or cc = completion code (timeout if none);
 *          S = USBSTS, CR = CRCR (hex) at the time of the command
 *   E2     root port reset result (PED and speed)
 *   E3     Address Device command result
 *   E4     Get Device Descriptor result (VID:PID on success)
 *   EV     keyboard input report received (flashes on each report)
 * Console log output is suppressed in this mode; serial logging is unchanged.
 */

void usb_status_init(void);
void usb_status_handoff(bool os_owned);
void usb_status_init_step(uint8_t step, bool ok);
void usb_status_root_port(uint8_t controller, uint8_t port);
void usb_status_device_class(uint8_t class_code);
void usb_status_interface(uint8_t class_code, uint8_t subclass, uint8_t protocol);
void usb_status_keyboard_bound(void);
void usb_status_event(void);
void usb_status_poll(void);
void usb_status_enable_slot(bool ok, uint8_t cc, uint8_t slot, uint32_t usbsts, uint64_t crcr);
void usb_status_port_reset(uint8_t controller, uint8_t port, bool performed, bool enabled, uint8_t speed);
void usb_status_address_device(bool ok, uint8_t cc, uint8_t slot);
void usb_status_device_descriptor(bool ok, uint8_t cc, uint16_t vendor_id, uint16_t product_id);

#endif
