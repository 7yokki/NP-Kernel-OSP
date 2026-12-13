#ifndef NPK_USB_GENERIC_MOUSE_H
#define NPK_USB_GENERIC_MOUSE_H

#include <npk/types.h>

int usb_generic_mouse_register_driver(void);
void usb_generic_mouse_receive_report(uint8_t slot_id, uint8_t interface_number,
                                      const uint8_t *report, size_t length);

#endif
