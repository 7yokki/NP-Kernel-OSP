#ifndef NPK_R8169_H
#define NPK_R8169_H

#include "types.h"

/* Packet I/O is limited to the RTL8168B/RTL8111B MAC-version-17 profile
 * (XID & 0x7c8 == 0x380).  The driver exposes bounded raw Ethernet polling
 * through the shared netdev API; it does not provide a TCP/IP stack.  Unknown
 * XIDs remain discovery-only and are never reset or given DMA addresses. */
typedef struct {
    uint16_t mask;
    uint16_t value;
    uint8_t mac_version;
    const char *model;
} npk_r8169_xid_profile_t;

const npk_r8169_xid_profile_t *r8169_classify_xid(uint16_t xid);
size_t r8169_identify_devices(void);
ssize_t r8169_status_snapshot(char *buffer, size_t capacity);

#endif
