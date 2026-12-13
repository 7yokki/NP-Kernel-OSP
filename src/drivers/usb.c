#include <npk/device_manager.h>
#include <npk/log.h>
#include <npk/memory.h>
#include <npk/usb.h>
#include <npk/usb_generic_keyboard.h>
#include <npk/usb_generic_mouse.h>
#include <npk/usb_status.h>

/*
 * Gereken (npk/usb.h) eklemeleri:
 *   void usb_device_detached(uint8_t slot_id);
 *   bool usb_get_hid_mouse_info(uint8_t slot_id, uint8_t interface_number,
 *                               usb_hid_keyboard_info_t *info);
 * Gereken (npk/device_manager.h):
 *   void devmgr_unregister_device(const npk_device_identity_t *identity);
 */

#define USB_DESCRIPTOR_DEVICE 1U
#define USB_DESCRIPTOR_CONFIGURATION 2U
#define USB_DESCRIPTOR_INTERFACE 4U
#define USB_DESCRIPTOR_ENDPOINT 5U
#define USB_DESCRIPTOR_HID 0x21U
#define USB_DESCRIPTOR_HID_REPORT 0x22U
#define USB_REQUEST_SET_CONFIGURATION 9U
#define USB_REQTYPE_CLASS_INTERFACE_OUT 0x21U
#define HID_REQUEST_SET_IDLE 0x0AU
#define HID_REQUEST_SET_PROTOCOL 0x0BU
#define HID_PROTOCOL_KEYBOARD 1U
#define HID_PROTOCOL_MOUSE 2U
#define USB_DEVICE_DESCRIPTOR_SIZE 18U
#define USB_DEVICE_DESCRIPTOR_MINIMUM 8U
#define USB_CONFIGURATION_HEADER_SIZE 9U
#define USB_INTERFACE_DESCRIPTOR_SIZE 9U
#define USB_ENDPOINT_DESCRIPTOR_SIZE 7U
#define USB_MAX_CONFIGURATION_BYTES NPK_PAGE_SIZE
#define USB_MAX_HID_INTERFACES 32U          /* sistem genelinde klavye+fare */
#define USB_MAX_HID_PER_DEVICE 8U           /* tek cihazdaki boot HID arayuzu */
#define USB_MAX_TRACKED_DEVICES 32U
#define USB_MAX_INTERFACES_PER_DEVICE 16U
#define USB_MAX_INTERRUPT_IN_PER_INTERFACE 4U

typedef struct {
    uint8_t address;
    uint8_t interval;
    uint16_t max_packet_size;
    bool unsupported_packet_encoding;
} usb_endpoint_parse_t;

typedef struct {
    bool active;
    uint8_t number;
    uint8_t alternate;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t protocol;
    uint8_t endpoint_count;
    uint8_t interrupt_in_count;
    usb_endpoint_parse_t interrupt_in[USB_MAX_INTERRUPT_IN_PER_INTERFACE];
    uint16_t report_descriptor_length;
} usb_interface_parse_t;

/* Hot-unplug'ta aygit yoneticisinden geri alabilmek icin kayit defteri. */
typedef struct {
    bool used;
    uint8_t slot_id;
    uint8_t root_port;
    uint16_t vendor_id;
    uint16_t product_id;
    uint8_t revision;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t protocol;
    uint8_t interface_count;
    struct {
        uint8_t number;
        uint8_t class_code;
        uint8_t subclass;
        uint8_t protocol;
    } interfaces[USB_MAX_INTERFACES_PER_DEVICE];
} usb_tracked_device_t;

static uint8_t configuration_buffer[USB_MAX_CONFIGURATION_BYTES];
static usb_hid_keyboard_info_t hid_interfaces[USB_MAX_HID_INTERFACES];
static size_t hid_interface_count;
static usb_tracked_device_t tracked_devices[USB_MAX_TRACKED_DEVICES];

/* table_lock: tablolar (poll baglamindan da okunur). identify_lock: numaralandirmayi
 * seri hale getirir, configuration_buffer paylasimlidir. */
static volatile uint8_t table_lock;
static volatile uint8_t identify_lock;

static inline void usb_lock(volatile uint8_t *lock) {
    while (__atomic_test_and_set(lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
    }
}

static inline void usb_unlock(volatile uint8_t *lock) {
    __atomic_clear(lock, __ATOMIC_RELEASE);
}

static uint16_t read_le16(const uint8_t *bytes) {
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static bool valid_ep0_packet_size(uint8_t speed, uint8_t descriptor_value,
                                  uint16_t *xhci_packet_size) {
    if (!xhci_packet_size) return false;
    if (speed == 1U) {
        if (descriptor_value != 8U && descriptor_value != 16U &&
            descriptor_value != 32U && descriptor_value != 64U) return false;
        *xhci_packet_size = descriptor_value;
        return true;
    }
    if (speed == 2U) {
        if (descriptor_value != 8U) return false;
        *xhci_packet_size = 8U;
        return true;
    }
    if (speed == 3U) {
        if (descriptor_value != 64U) return false;
        *xhci_packet_size = 64U;
        return true;
    }
    if (speed == 4U) {
        if (descriptor_value != 9U) return false;
        *xhci_packet_size = 512U;
        return true;
    }
    return false;
}

/*
 * Boot protokollu HID: klavye (protokol 1) ve fare (protokol 2).
 * DUZELTME: eski kod max_packet_size >= 8 istiyordu; cok sayida (ozellikle
 * low-speed) fare wMaxPacketSize = 4 bildirir ve reddediliyordu. Boot fare raporu
 * 3 bayt, klavye raporu 8 bayttir.
 */
static bool valid_boot_hid_candidate(const usb_interface_parse_t *interface) {
    if (!interface || !interface->active) return false;
    if (interface->class_code != 0x03U) return false;
    if (interface->subclass != 0x01U && interface->subclass != 0x00U) return false;
    if (interface->protocol != HID_PROTOCOL_KEYBOARD &&
        interface->protocol != HID_PROTOCOL_MOUSE &&
        interface->protocol != 0U) return false;
    /* 03/00/00 has no declared protocol; the report-descriptor check in the
     * keyboard driver decides whether it is really a Keyboard Application. */
    uint16_t minimum = interface->protocol == HID_PROTOCOL_MOUSE ? 3U : 8U;
    if (interface->interrupt_in_count == 0U ||
        interface->report_descriptor_length == 0U) return false;
    size_t limit = interface->interrupt_in_count;
    if (limit > USB_MAX_INTERRUPT_IN_PER_INTERFACE)
        limit = USB_MAX_INTERRUPT_IN_PER_INTERFACE;
    for (size_t i = 0; i < limit; ++i) {
        const usb_endpoint_parse_t *endpoint = &interface->interrupt_in[i];
        if (endpoint->unsupported_packet_encoding ||
            endpoint->max_packet_size < minimum || endpoint->interval == 0U ||
            (endpoint->address & 0x80U) == 0U ||
            (endpoint->address & 0x0fU) == 0U)
            return false;
    }
    return true;
}

static npk_device_identity_t make_identity(uint8_t root_port, uint8_t slot_id,
                                           uint16_t vendor_id, uint16_t product_id,
                                           uint8_t class_code, uint8_t subclass,
                                           uint8_t protocol, uint8_t revision,
                                           uint8_t interface_number) {
    npk_device_identity_t identity = {
        .bus = NPK_DEVICE_BUS_USB,
        .location = ((uint64_t)root_port << 32) | slot_id,
        .vendor_id = vendor_id,
        .product_id = product_id,
        .class_code = class_code,
        .subclass = subclass,
        .protocol = protocol,
        .revision = revision,
        .interface_number = interface_number
    };
    return identity;
}

/* ---- Takip tablosu ---------------------------------------------------- */

static bool track_device(uint8_t slot_id, uint8_t root_port, uint16_t vendor_id,
                         uint16_t product_id, uint8_t revision, uint8_t class_code,
                         uint8_t subclass, uint8_t protocol) {
    bool ok = false;
    usb_lock(&table_lock);
    usb_tracked_device_t *slot = NULL;
    for (size_t i = 0; i < USB_MAX_TRACKED_DEVICES; ++i) {
        if (tracked_devices[i].used && tracked_devices[i].slot_id == slot_id) {
            slot = &tracked_devices[i];
            break;
        }
        if (!slot && !tracked_devices[i].used) slot = &tracked_devices[i];
    }
    if (slot) {
        *slot = (usb_tracked_device_t){
            .used = true, .slot_id = slot_id, .root_port = root_port,
            .vendor_id = vendor_id, .product_id = product_id, .revision = revision,
            .class_code = class_code, .subclass = subclass, .protocol = protocol
        };
        ok = true;
    }
    usb_unlock(&table_lock);
    return ok;
}

static bool track_interface(uint8_t slot_id, uint8_t number, uint8_t class_code,
                            uint8_t subclass, uint8_t protocol) {
    bool ok = false;
    usb_lock(&table_lock);
    for (size_t i = 0; i < USB_MAX_TRACKED_DEVICES; ++i) {
        usb_tracked_device_t *t = &tracked_devices[i];
        if (t->used && t->slot_id == slot_id) {
            if (t->interface_count < USB_MAX_INTERFACES_PER_DEVICE) {
                uint8_t n = t->interface_count++;
                t->interfaces[n].number = number;
                t->interfaces[n].class_code = class_code;
                t->interfaces[n].subclass = subclass;
                t->interfaces[n].protocol = protocol;
                ok = true;
            }
            break;
        }
    }
    usb_unlock(&table_lock);
    return ok;
}

static bool slot_is_tracked(uint8_t slot_id) {
    bool found = false;
    for (size_t i = 0; i < USB_MAX_TRACKED_DEVICES; ++i)
        if (tracked_devices[i].used && tracked_devices[i].slot_id == slot_id) found = true;
    return found;
}

static void remember_hid_interface(const usb_hid_keyboard_info_t *info) {
    if (!info) return;
    usb_lock(&table_lock);
    if (!slot_is_tracked(info->slot_id)) {
        /* Numaralandirma sirasinda cihaz cekildi. */
        usb_unlock(&table_lock);
        return;
    }
    if (hid_interface_count >= USB_MAX_HID_INTERFACES) {
        usb_unlock(&table_lock);
        log_message(LOG_WARN, "usb", "boot HID metadata table is full");
        return;
    }
    hid_interfaces[hid_interface_count++] = *info;
    usb_unlock(&table_lock);
}

static bool get_hid_info(uint8_t slot_id, uint8_t interface_number, uint8_t protocol,
                         usb_hid_keyboard_info_t *info) {
    if (!info) return false;
    bool found = false;
    usb_lock(&table_lock);
    for (size_t i = 0; i < hid_interface_count; ++i) {
        const usb_hid_keyboard_info_t *c = &hid_interfaces[i];
        if (c->slot_id == slot_id && c->interface_number == interface_number &&
            (c->interface_protocol == protocol ||
             (protocol == HID_PROTOCOL_KEYBOARD && c->interface_protocol == 0U))) {
            *info = *c;
            found = true;
            break;
        }
    }
    usb_unlock(&table_lock);
    return found;
}

bool usb_get_hid_keyboard_info(uint8_t slot_id, uint8_t interface_number,
                               usb_hid_keyboard_info_t *info) {
    return get_hid_info(slot_id, interface_number, HID_PROTOCOL_KEYBOARD, info);
}

bool usb_get_hid_mouse_info(uint8_t slot_id, uint8_t interface_number,
                            usb_hid_keyboard_info_t *info) {
    return get_hid_info(slot_id, interface_number, HID_PROTOCOL_MOUSE, info);
}

void usb_route_hid_report(uint8_t slot_id, uint8_t interface_number,
                          const uint8_t *report, size_t length) {
    if (!report || !length) return;
    usb_hid_keyboard_info_t info;
    if (usb_get_hid_keyboard_info(slot_id, interface_number, &info)) {
        usb_generic_keyboard_receive_report(slot_id, interface_number, report, length);
        return;
    }
    if (usb_get_hid_mouse_info(slot_id, interface_number, &info))
        usb_generic_mouse_receive_report(slot_id, interface_number, report, length);
}

/* Slota ait her seyi (HID metadata + aygit yoneticisi kayitlari) siler. */
static bool purge_slot(uint8_t slot_id) {
    usb_tracked_device_t copy;
    bool had = false;

    usb_lock(&table_lock);
    size_t out = 0;
    for (size_t i = 0; i < hid_interface_count; ++i) {
        if (hid_interfaces[i].slot_id != slot_id) hid_interfaces[out++] = hid_interfaces[i];
    }
    hid_interface_count = out;
    for (size_t i = 0; i < USB_MAX_TRACKED_DEVICES; ++i) {
        if (tracked_devices[i].used && tracked_devices[i].slot_id == slot_id) {
            copy = tracked_devices[i];
            tracked_devices[i].used = false;
            had = true;
            break;
        }
    }
    usb_unlock(&table_lock);
    if (!had) return false;

    for (uint8_t i = 0; i < copy.interface_count; ++i) {
        npk_device_identity_t identity = make_identity(
            copy.root_port, copy.slot_id, copy.vendor_id, copy.product_id,
            copy.interfaces[i].class_code, copy.interfaces[i].subclass,
            copy.interfaces[i].protocol, copy.revision, copy.interfaces[i].number);
        (void)devmgr_unregister_device(&identity);
    }
    npk_device_identity_t device_identity = make_identity(
        copy.root_port, copy.slot_id, copy.vendor_id, copy.product_id,
        copy.class_code, copy.subclass, copy.protocol, copy.revision, 0xff);
    (void)devmgr_unregister_device(&device_identity);
    return true;
}

/* xHCI surucusu bir cihaz cekildiginde (port status change, CCS=0) cagirir. */
void usb_device_detached(uint8_t slot_id) {
    if (purge_slot(slot_id))
        LOG_INFOF("usb", "USB device removed, slot released", slot_id);
}

/* ---- Descriptor ayristirma -------------------------------------------- */

static bool parse_hid_report_descriptor_length(usb_interface_parse_t *interface,
                                               const uint8_t *descriptor,
                                               size_t length) {
    if (!interface || !descriptor || length < 6U || descriptor[0] > length ||
        descriptor[1] != USB_DESCRIPTOR_HID) return false;
    size_t declared = descriptor[5];
    if (!declared || declared > (length - 6U) / 3U) return false;
    for (size_t i = 0; i < declared; ++i) {
        size_t item = 6U + i * 3U;
        if (descriptor[item] == USB_DESCRIPTOR_HID_REPORT) {
            uint16_t report_length = read_le16(&descriptor[item + 1U]);
            if (!report_length) return false;
            interface->report_descriptor_length = report_length;
            return true;
        }
    }
    return false;
}

static void finish_interface(const usb_interface_parse_t *current, bool have_current,
                             usb_interface_parse_t *list, size_t *count) {
    if (!have_current || *count >= USB_MAX_HID_PER_DEVICE) return;
    if (valid_boot_hid_candidate(current)) list[(*count)++] = *current;
}

static void register_configuration_interfaces(uint8_t slot_id, uint8_t root_port,
                                              uint8_t speed, uint16_t vendor_id,
                                              uint16_t product_id, uint8_t revision,
                                              uint16_t total_length) {
    size_t offset = 0;
    unsigned registered = 0;
    usb_interface_parse_t current = {0};
    bool have_current = false;
    usb_interface_parse_t candidates[USB_MAX_HID_PER_DEVICE];
    size_t candidate_count = 0;

    /* 1. gecis: arayuzleri tek tek ayristir. DUZELTME: eski kod, HID descriptor'u
     * endpoint'ten once geldiginde ve arayuz numarasi 0 degilse (kompozit cihazlar)
     * klavyeyi hic bulamiyordu; ayrica yalnizca tek klavye destekliyordu. */
    while (offset < total_length) {
        size_t remaining = (size_t)total_length - offset;
        if (remaining < 2U) {
            log_message(LOG_WARN, "usb", "truncated configuration descriptor header");
            return;
        }
        uint8_t descriptor_length = configuration_buffer[offset];
        uint8_t descriptor_type = configuration_buffer[offset + 1U];
        if (descriptor_length < 2U || descriptor_length > remaining) {
            log_message(LOG_WARN, "usb", "invalid configuration descriptor length");
            return;
        }
        const uint8_t *descriptor = &configuration_buffer[offset];
        if (descriptor_type == USB_DESCRIPTOR_INTERFACE) {
            if (descriptor_length < USB_INTERFACE_DESCRIPTOR_SIZE) {
                log_message(LOG_WARN, "usb", "short USB interface descriptor");
                return;
            }
            finish_interface(&current, have_current, candidates, &candidate_count);
            current = (usb_interface_parse_t){
                .active = descriptor[3] == 0U,
                .number = descriptor[2],
                .alternate = descriptor[3],
                .class_code = descriptor[5],
                .subclass = descriptor[6],
                .protocol = descriptor[7],
                .endpoint_count = descriptor[4]
            };
            have_current = true;
        } else if (have_current && current.active && descriptor_type == USB_DESCRIPTOR_HID) {
            if (!parse_hid_report_descriptor_length(&current, descriptor, descriptor_length))
                current.report_descriptor_length = 0;
        } else if (have_current && current.active && descriptor_type == USB_DESCRIPTOR_ENDPOINT) {
            if (descriptor_length < USB_ENDPOINT_DESCRIPTOR_SIZE) {
                log_message(LOG_WARN, "usb", "short USB endpoint descriptor");
                return;
            }
            uint8_t endpoint_address = descriptor[2];
            uint8_t attributes = descriptor[3];
            if ((attributes & 0x03U) == 0x03U && (endpoint_address & 0x80U)) {
                if (current.interrupt_in_count < USB_MAX_INTERRUPT_IN_PER_INTERFACE) {
                    usb_endpoint_parse_t *endpoint =
                        &current.interrupt_in[current.interrupt_in_count];
                    uint16_t raw_packet_size = read_le16(&descriptor[4]);
                    endpoint->address = endpoint_address;
                    endpoint->unsupported_packet_encoding =
                        (raw_packet_size & 0xf800U) != 0U;
                    endpoint->max_packet_size =
                        (uint16_t)(raw_packet_size & 0x07ffU);
                    endpoint->interval = descriptor[6];
                }
                ++current.interrupt_in_count;
            }
        }
        offset += descriptor_length;
    }
    finish_interface(&current, have_current, candidates, &candidate_count);

    /* 2. xHCI: SET_CONFIGURATION once selected (device must be in Configured
     * state), then every candidate interrupt endpoint is added with
     * Configure Endpoint. SuperSpeed/composite devices reject Configure
     * Endpoint while still in the Address state. */
    uint8_t configuration_value = configuration_buffer[5];
    usb_hid_keyboard_info_t configured[USB_MAX_HID_PER_DEVICE];
    size_t configured_count = 0;

    if (configuration_value && candidate_count) {
        if (!xhci_control_request(slot_id, 0x00U, USB_REQUEST_SET_CONFIGURATION,
                                  configuration_value, 0U, NULL, 0U, 0U, NULL)) {
            log_message(LOG_WARN, "usb", "USB SET_CONFIGURATION request failed");
            return;
        }
    }

    for (size_t i = 0; i < candidate_count && configuration_value; ++i) {
        const usb_interface_parse_t *c = &candidates[i];
        size_t limit = c->interrupt_in_count;
        if (limit > USB_MAX_INTERRUPT_IN_PER_INTERFACE)
            limit = USB_MAX_INTERRUPT_IN_PER_INTERFACE;
        size_t first_ok = limit;
        for (size_t j = 0; j < limit; ++j) {
            const usb_endpoint_parse_t *endpoint = &c->interrupt_in[j];
            if (!xhci_configure_interrupt_in(slot_id, speed, endpoint->address,
                                             endpoint->max_packet_size,
                                             endpoint->interval, c->number)) {
                LOG_WARNF("usb", "xHCI rejected a boot HID interrupt endpoint",
                          ((uint64_t)c->number << 16) | endpoint->address);
                continue;
            }
            if (first_ok == limit) first_ok = j;
        }
        if (first_ok == limit) {
            log_message(LOG_WARN, "usb", "no interrupt endpoint configured for HID interface");
            continue;
        }
        const usb_endpoint_parse_t *first = &c->interrupt_in[first_ok];
        configured[configured_count++] = (usb_hid_keyboard_info_t){
            .root_port = root_port,
            .slot_id = slot_id,
            .speed = speed,
            .interface_number = c->number,
            .interface_protocol = c->protocol,
            .configuration_value = configuration_value,
            .endpoint_address = first->address,
            .interval = first->interval,
            .max_packet_size = first->max_packet_size,
            .report_descriptor_length = c->report_descriptor_length
        };
    }

    if (configured_count) {
        for (size_t i = 0; i < configured_count; ++i) {
            uint8_t iface = configured[i].interface_number;
            /* Klavye 8 baytlik boot raporunda kalir; fare report protokolune
             * gecer cunku tekerlek alani yalnizca report descriptor'da vardir. */
            uint8_t protocol = configured[i].interface_protocol == HID_PROTOCOL_MOUSE
                                   ? 1U : 0U;
            if (!xhci_control_request(slot_id, USB_REQTYPE_CLASS_INTERFACE_OUT,
                                      HID_REQUEST_SET_PROTOCOL, protocol, iface,
                                      NULL, 0U, 0U, NULL))
                LOG_WARNF("usb", "HID SET_PROTOCOL failed", iface);
            /* Idle=0: sadece degisimde rapor. Cihaz STALL'layabilir (gecerli),
             * bu yuzden hata olarak sayilmaz. */
            (void)xhci_control_request(slot_id, USB_REQTYPE_CLASS_INTERFACE_OUT,
                                       HID_REQUEST_SET_IDLE, 0U, iface,
                                       NULL, 0U, 0U, NULL);
            remember_hid_interface(&configured[i]);
            log_message(LOG_INFO, "usb",
                        configured[i].interface_protocol == HID_PROTOCOL_KEYBOARD
                        ? "boot keyboard endpoint configured and device selected"
                        : "boot mouse endpoint configured and device selected");
        }
    }

    /* 3. gecis: aygit yoneticisine arayuzleri kaydet ve takibe al. */
    offset = 0;
    while (offset < total_length) {
        size_t remaining = (size_t)total_length - offset;
        if (remaining < 2U) return;
        uint8_t descriptor_length = configuration_buffer[offset];
        uint8_t descriptor_type = configuration_buffer[offset + 1U];
        if (descriptor_length < 2U || descriptor_length > remaining) return;
        if (descriptor_type == USB_DESCRIPTOR_INTERFACE &&
            descriptor_length >= USB_INTERFACE_DESCRIPTOR_SIZE &&
            configuration_buffer[offset + 3U] == 0U) {
            uint8_t interface_number = configuration_buffer[offset + 2U];
            uint8_t class_code = configuration_buffer[offset + 5U];
            uint8_t subclass = configuration_buffer[offset + 6U];
            uint8_t protocol = configuration_buffer[offset + 7U];
            npk_device_identity_t identity = make_identity(
                root_port, slot_id, vendor_id, product_id, class_code, subclass,
                protocol, revision, interface_number);
            if (!track_interface(slot_id, interface_number, class_code, subclass, protocol)) {
                log_message(LOG_WARN, "usb", "interface could not be tracked (device gone or table full)");
            } else if (!devmgr_register_device(&identity)) {
                log_message(LOG_ERROR, "usb", "interface identity could not be added to manager");
            } else {
                LOG_INFOF("usb", "USB interface class/subclass/protocol",
                          ((uint64_t)class_code << 16) |
                          ((uint64_t)subclass << 8) | protocol);
                usb_status_interface(class_code, subclass, protocol);
                LOG_INFOF("usb", "USB interface number", interface_number);
                ++registered;
            }
        }
        offset += descriptor_length;
    }
    LOG_INFOF("usb", "configuration interfaces registered", registered);
}

void usb_init(void) {
    usb_lock(&table_lock);
    hid_interface_count = 0;
    for (size_t i = 0; i < USB_MAX_TRACKED_DEVICES; ++i) tracked_devices[i].used = false;
    usb_unlock(&table_lock);
    log_message(LOG_INFO, "usb", "USB HID and xHCI drivers initializing");
    int result = usb_generic_keyboard_register_driver();
    if (result != 0) {
        LOG_ERRORF("usb", "generic HID keyboard driver registration failed",
                   (uint64_t)(uint32_t)result);
        return;
    }
    result = usb_generic_mouse_register_driver();
    if (result != 0) {
        LOG_ERRORF("usb", "generic HID mouse driver registration failed",
                   (uint64_t)(uint32_t)result);
        return;
    }
    result = xhci_register_driver();
    if (result != 0) {
        LOG_ERRORF("usb", "xHCI driver registration failed", (uint64_t)(uint32_t)result);
        return;
    }
    log_message(LOG_INFO, "usb", "USB HID keyboard/mouse and xHCI drivers registered");
}

void usb_poll(void) {
    xhci_poll_keyboard_inputs();
    usb_status_poll();
}

static bool identify_locked(uint8_t slot_id, uint8_t root_port, uint8_t speed) {
    /* Hot-plug: slot numaralari yeniden kullanilir; eski kayit kalmissa temizle. */
    (void)purge_slot(slot_id);

    uint8_t descriptor[USB_DEVICE_DESCRIPTOR_SIZE] = {0};
    if (!xhci_get_descriptor(slot_id, USB_DESCRIPTOR_DEVICE, 0U,
                             USB_DEVICE_DESCRIPTOR_MINIMUM, descriptor, sizeof(descriptor))) {
        LOG_WARNF("usb", "initial 8-byte device descriptor request failed", slot_id);
        usb_status_device_descriptor(false, xhci_last_completion_code(), 0, 0);
        return false;
    }
    if (descriptor[0] != USB_DEVICE_DESCRIPTOR_SIZE ||
        descriptor[1] != USB_DESCRIPTOR_DEVICE) {
        LOG_WARNF("usb", "invalid initial USB device descriptor header", slot_id);
        return false;
    }

    uint16_t packet_size;
    if (!valid_ep0_packet_size(speed, descriptor[7], &packet_size)) {
        LOG_WARNF("usb", "invalid EP0 packet size for reported speed", descriptor[7]);
        return false;
    }
    if (!xhci_update_ep0_max_packet(slot_id, packet_size)) {
        LOG_WARNF("usb", "EP0 context packet-size update failed", packet_size);
        return false;
    }

    if (!xhci_get_descriptor(slot_id, USB_DESCRIPTOR_DEVICE, 0U,
                             USB_DEVICE_DESCRIPTOR_SIZE, descriptor, sizeof(descriptor))) {
        LOG_WARNF("usb", "full device descriptor request failed", slot_id);
        usb_status_device_descriptor(false, xhci_last_completion_code(), 0, 0);
        return false;
    }
    if (descriptor[0] != USB_DEVICE_DESCRIPTOR_SIZE ||
        descriptor[1] != USB_DESCRIPTOR_DEVICE) {
        LOG_WARNF("usb", "invalid full USB device descriptor", slot_id);
        return false;
    }

    uint16_t usb_bcd = read_le16(&descriptor[2]);
    uint16_t vendor_id = read_le16(&descriptor[8]);
    uint16_t product_id = read_le16(&descriptor[10]);
    uint16_t device_bcd = read_le16(&descriptor[12]);

    log_message(LOG_INFO, "usb", "USB standard device descriptor received");
    LOG_INFOF("usb", "root port", root_port);
    LOG_INFOF("usb", "xHCI slot", slot_id);
    LOG_INFOF("usb", "port speed code", speed);
    LOG_INFOF("usb", "USB VID:PID", ((uint64_t)vendor_id << 16) | product_id);
    LOG_INFOF("usb", "USB BCD version", usb_bcd);
    LOG_INFOF("usb", "device BCD version", device_bcd);
    LOG_INFOF("usb", "device class/subclass/protocol",
              ((uint64_t)descriptor[4] << 16) |
              ((uint64_t)descriptor[5] << 8) | descriptor[6]);
    LOG_INFOF("usb", "EP0 maximum packet size", packet_size);
    LOG_INFOF("usb", "manufacturer/product/serial string indexes",
              ((uint64_t)descriptor[14] << 16) |
              ((uint64_t)descriptor[15] << 8) | descriptor[16]);
    LOG_INFOF("usb", "configuration count", descriptor[17]);
    usb_status_device_class(descriptor[4]);
    usb_status_device_descriptor(true, 0, vendor_id, product_id);

    if (!track_device(slot_id, root_port, vendor_id, product_id, (uint8_t)usb_bcd,
                      descriptor[4], descriptor[5], descriptor[6])) {
        log_message(LOG_ERROR, "usb", "USB device tracking table is full; device ignored");
        return false;
    }
    npk_device_identity_t device_identity = make_identity(
        root_port, slot_id, vendor_id, product_id, descriptor[4], descriptor[5],
        descriptor[6], (uint8_t)usb_bcd, 0xff);
    if (!devmgr_register_device(&device_identity))
        log_message(LOG_ERROR, "usb", "device identity could not be added to manager");

    if (descriptor[17] == 0U) {
        log_message(LOG_INFO, "usb", "device has no configuration descriptors");
        return true;
    }

    uint8_t configuration_header[USB_CONFIGURATION_HEADER_SIZE] = {0};
    if (!xhci_get_descriptor(slot_id, USB_DESCRIPTOR_CONFIGURATION, 0U,
                             USB_CONFIGURATION_HEADER_SIZE, configuration_header,
                             sizeof(configuration_header))) {
        LOG_WARNF("usb", "configuration descriptor header request failed", slot_id);
        return false;
    }
    if (configuration_header[0] < USB_CONFIGURATION_HEADER_SIZE ||
        configuration_header[1] != USB_DESCRIPTOR_CONFIGURATION) {
        LOG_WARNF("usb", "invalid USB configuration descriptor header", slot_id);
        return false;
    }
    uint16_t total_length = read_le16(&configuration_header[2]);
    if (total_length < USB_CONFIGURATION_HEADER_SIZE ||
        total_length > USB_MAX_CONFIGURATION_BYTES) {
        LOG_WARNF("usb", "USB configuration total length outside supported bound", total_length);
        return false;
    }
    if (!xhci_get_descriptor(slot_id, USB_DESCRIPTOR_CONFIGURATION, 0U,
                             total_length, configuration_buffer,
                             sizeof(configuration_buffer))) {
        LOG_WARNF("usb", "full configuration descriptor request failed", slot_id);
        return false;
    }
    if (configuration_buffer[0] < USB_CONFIGURATION_HEADER_SIZE ||
        configuration_buffer[0] > total_length ||
        configuration_buffer[1] != USB_DESCRIPTOR_CONFIGURATION ||
        read_le16(&configuration_buffer[2]) != total_length) {
        LOG_WARNF("usb", "invalid full USB configuration descriptor", slot_id);
        return false;
    }

    log_message(LOG_INFO, "usb", "USB configuration descriptor received");
    LOG_INFOF("usb", "configuration descriptor bytes", total_length);
    LOG_INFOF("usb", "declared interface count", configuration_buffer[4]);
    register_configuration_interfaces(slot_id, root_port, speed, vendor_id, product_id,
                                      (uint8_t)usb_bcd, total_length);
    return true;
}

/* xHCI surucusu: cihaz baglandi + Address Device tamamlandi -> bunu cagirir.
 * false donerse cagiran slot'u serbest birakip portu yeniden denemelidir. */
bool usb_identify_xhci_device(uint8_t slot_id, uint8_t root_port, uint8_t speed) {
    usb_lock(&identify_lock);
    bool ok = identify_locked(slot_id, root_port, speed);
    usb_unlock(&identify_lock);
    return ok;
}
