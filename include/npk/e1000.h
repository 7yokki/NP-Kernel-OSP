#ifndef NPK_E1000_H
#define NPK_E1000_H

#include "netdev.h"

/*
 * First packet-I/O slice: QEMU's Intel 82540EM (PCI 8086:100e) only.
 * Registration is explicit because the current kernel boot path does not
 * start a network worker yet.  No interrupt or protocol stack is implied.
 */
int e1000_register_driver(void);

/* Poll all registered e1000 devices and return frames delivered to netdev. */
size_t e1000_poll(void);

/* This is also the callback installed in each registered netdev. */
int e1000_transmit(npk_netdev_t *device, const uint8_t *frame, size_t length);

#endif
