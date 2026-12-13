#include <npk/console.h>
#include <npk/device_manager.h>
#include <npk/keyboard.h>
#include <npk/log.h>
#include <npk/mouse.h>
#include <npk/string.h>
#include <npk/usb.h>
#include <npk/usb_generic_mouse.h>

#define HID_CLASS 0x03U
#define HID_SUBCLASS_BOOT 0x01U
#define HID_PROTOCOL_MOUSE 0x02U
#define HID_DESCRIPTOR_REPORT 0x22U
#define HID_GET_DESCRIPTOR 0x06U
#define HID_SET_PROTOCOL 0x0bU
#define HID_SET_IDLE 0x0aU
#define USB_GENERIC_MOUSE_MAX_REPORT_DESCRIPTOR 4096U
#define USB_GENERIC_MOUSE_MAX_SLOTS 64U
#define USB_GENERIC_MOUSE_MAX_INTERFACES 32U
#define NPK_INPUT_REL_WHEEL 8U

typedef struct {
    bool valid;
    bool has_report_id;
    uint8_t report_id;
    bool has_x, has_y, has_wheel;
    uint16_t x_offset, y_offset, wheel_offset;
    uint8_t x_size, y_size, wheel_size;
    uint16_t button_offset;
    uint8_t button_count;
} usb_mouse_layout_t;

typedef struct {
    usb_mouse_layout_t layout;
    uint8_t buttons;
} usb_mouse_state_t;

static usb_mouse_state_t mouse_states[USB_GENERIC_MOUSE_MAX_SLOTS + 1U][USB_GENERIC_MOUSE_MAX_INTERFACES];
static uint8_t report_descriptor[USB_GENERIC_MOUSE_MAX_REPORT_DESCRIPTOR];

static const npk_device_id_t mouse_ids[] = {
    {
        .bus = NPK_DEVICE_BUS_USB,
        .match_flags = NPK_DEVICE_MATCH_CLASS | NPK_DEVICE_MATCH_SUBCLASS |
                       NPK_DEVICE_MATCH_PROTOCOL,
        .class_code = HID_CLASS,
        .subclass = HID_SUBCLASS_BOOT,
        .protocol = HID_PROTOCOL_MOUSE
    },
    {
        .bus = NPK_DEVICE_BUS_USB,
        .match_flags = NPK_DEVICE_MATCH_CLASS | NPK_DEVICE_MATCH_SUBCLASS |
                       NPK_DEVICE_MATCH_PROTOCOL,
        .class_code = HID_CLASS,
        .subclass = 0x00U,
        .protocol = HID_PROTOCOL_MOUSE
    }
};

/*
 * Bounded HID report-descriptor walk. Records the bit offset/size of the X,
 * Y, wheel and first three button fields of the mouse's input report. No
 * dynamic memory and no recursion; anything unexpected aborts parsing and the
 * caller falls back to the standardized three-byte boot report.
 */
static bool parse_mouse_layout(const uint8_t *bytes, size_t length,
                               usb_mouse_layout_t *layout) {
    memset(layout, 0, sizeof(*layout));
    if (!bytes || !length) return false;

    uint32_t usage_page = 0;
    uint32_t usages[8];
    unsigned usage_count = 0;
    uint32_t report_size = 0;
    uint32_t report_count = 0;
    uint32_t report_id = 0;
    int32_t logical_min = 0;
    uint32_t bit_offset = 0;
    unsigned collection_depth = 0;
    bool mouse_application = false;

    for (size_t offset = 0; offset < length;) {
        uint8_t prefix = bytes[offset++];
        if (prefix == 0xfeU) { /* Long item: skip payload. */
            if (length - offset < 2U) return false;
            size_t long_size = bytes[offset++];
            ++offset;
            if (long_size > length - offset) return false;
            offset += long_size;
            continue;
        }
        unsigned size_code = prefix & 3U;
        size_t item_size = size_code == 3U ? 4U : size_code;
        if (item_size > length - offset) return false;
        uint32_t value = 0;
        for (size_t i = 0; i < item_size; ++i)
            value |= (uint32_t)bytes[offset + i] << (8U * i);
        offset += item_size;
        /* Sign-extend short items so negative logical minimums parse. */
        uint32_t signed_value = value;
        unsigned value_bits = (unsigned)(item_size * 8U);
        if (value_bits != 0U && value_bits < 32U &&
            (signed_value & (1U << (value_bits - 1U))) != 0U)
            signed_value |= ~0U << value_bits;

        unsigned item_type = (prefix >> 2) & 3U;
        unsigned tag = prefix >> 4;
        if (item_type == 1U) { /* Global item. */
            if (tag == 0U) usage_page = value;
            else if (tag == 1U) logical_min = (int32_t)signed_value;
            else if (tag == 7U) report_size = value;
            else if (tag == 8U) report_id = value & 0xffU;
            else if (tag == 9U) report_count = value;
        } else if (item_type == 2U) { /* Local item. */
            if (tag == 0U && usage_count < sizeof(usages) / sizeof(usages[0]))
                usages[usage_count++] = value;
        } else if (item_type == 0U) { /* Main item. */
            if (tag == 10U) { /* Collection. */
                if (collection_depth == 0U && value == 1U && usage_page == 1U &&
                    usage_count != 0U && (usages[0] == 2U || usages[0] == 1U))
                    mouse_application = true;
                ++collection_depth;
            } else if (tag == 12U) { /* End collection. */
                if (collection_depth) --collection_depth;
            } else if (tag == 8U) { /* Input. */
                bool constant = (value & 1U) != 0U;
                bool variable = (value & 2U) != 0U;
                if (!constant) {
                    if (usage_page == 9U && variable && logical_min == 0 &&
                        layout->button_count == 0U && report_count != 0U) {
                        layout->button_offset = (uint16_t)bit_offset;
                        layout->button_count = (uint8_t)(report_count > 8U ? 8U : report_count);
                    }
                    if (usage_page == 1U && variable && report_count >= 1U &&
                        report_size >= 1U && report_size <= 16U) {
                        unsigned fields = report_count > 8U ? 8U : (unsigned)report_count;
                        for (unsigned field = 0; field < fields; ++field) {
                            if (field >= usage_count) break;
                            uint16_t field_offset =
                                (uint16_t)(bit_offset + field * report_size);
                            if (usages[field] == 0x30U) {
                                layout->x_offset = field_offset;
                                layout->x_size = (uint8_t)report_size;
                                layout->has_x = true;
                            } else if (usages[field] == 0x31U) {
                                layout->y_offset = field_offset;
                                layout->y_size = (uint8_t)report_size;
                                layout->has_y = true;
                            } else if (usages[field] == 0x38U) {
                                layout->wheel_offset = field_offset;
                                layout->wheel_size = (uint8_t)report_size;
                                layout->has_wheel = true;
                            }
                        }
                    }
                }
                bit_offset += (uint32_t)report_size * report_count;
                if (bit_offset > 0x7fffU) return false;
            }
            usage_count = 0;
        }
    }

    if (report_id != 0U) {
        layout->has_report_id = true;
        layout->report_id = (uint8_t)report_id;
        layout->button_offset = (uint16_t)(layout->button_offset + 8U);
        layout->x_offset = (uint16_t)(layout->x_offset + 8U);
        layout->y_offset = (uint16_t)(layout->y_offset + 8U);
        layout->wheel_offset = (uint16_t)(layout->wheel_offset + 8U);
    }
    layout->valid = mouse_application && layout->has_x && layout->has_y;
    return layout->valid;
}

static void boot_mouse_layout(usb_mouse_layout_t *layout) {
    memset(layout, 0, sizeof(*layout));
    layout->valid = true;
    layout->has_x = true;
    layout->has_y = true;
    layout->x_offset = 8U;
    layout->y_offset = 16U;
    layout->x_size = 8U;
    layout->y_size = 8U;
    layout->button_offset = 0U;
    layout->button_count = 3U;
}

static uint32_t extract_bits(const uint8_t *report, size_t length,
                             uint16_t bit_offset, uint8_t bit_size) {
    uint32_t value = 0;
    for (uint8_t i = 0; i < bit_size && i < 32U; ++i) {
        uint32_t bit = (uint32_t)bit_offset + i;
        if ((bit >> 3) >= length) break;
        value |= (uint32_t)((report[bit >> 3] >> (bit & 7U)) & 1U) << i;
    }
    return value;
}

static int32_t extract_signed(const uint8_t *report, size_t length,
                              uint16_t bit_offset, uint8_t bit_size) {
    if (bit_size == 0U || bit_size > 32U) return 0;
    uint32_t raw = extract_bits(report, length, bit_offset, bit_size);
    if (bit_size < 32U && (raw & (1U << (bit_size - 1U))) != 0U)
        raw |= ~0U << bit_size;
    return (int32_t)raw;
}

static int usb_generic_mouse_probe(npk_device_t *device) {
    if (!device || device->identity.bus != NPK_DEVICE_BUS_USB ||
        device->identity.interface_number == 0xffU)
        return -22;
    uint8_t slot_id = (uint8_t)device->identity.location;
    uint8_t interface_number = device->identity.interface_number;
    if (!slot_id || slot_id > USB_GENERIC_MOUSE_MAX_SLOTS) return -19;
    if (interface_number >= USB_GENERIC_MOUSE_MAX_INTERFACES) {
        log_message(LOG_WARN, "usb_hid_mouse", "HID interface number exceeds supported bound");
        return -22;
    }

    usb_hid_keyboard_info_t info;
    if (!usb_get_hid_mouse_info(slot_id, interface_number, &info)) {
        log_message(LOG_WARN, "usb_hid_mouse", "no validated mouse interface metadata");
        return -19;
    }
    if (!info.report_descriptor_length ||
        info.report_descriptor_length > sizeof(report_descriptor)) {
        log_message(LOG_WARN, "usb_hid_mouse", "HID report descriptor exceeds supported bound");
        return -22;
    }

    usb_mouse_state_t *state = &mouse_states[slot_id][interface_number];
    memset(state, 0, sizeof(*state));
    uint16_t actual = 0;
    bool parsed = xhci_control_request(slot_id, 0x81U, HID_GET_DESCRIPTOR,
                                       (uint16_t)((HID_DESCRIPTOR_REPORT << 8) | 0U),
                                       info.interface_number, report_descriptor,
                                       info.report_descriptor_length,
                                       sizeof(report_descriptor), &actual) &&
                  actual == info.report_descriptor_length &&
                  parse_mouse_layout(report_descriptor, actual, &state->layout);
    if (!parsed) {
        log_message(LOG_WARN, "usb_hid_mouse",
                    "report descriptor unavailable; using three-byte boot report");
        boot_mouse_layout(&state->layout);
    }

    /* HID 1.11: SET_PROTOCOL value 1 selects report-protocol reports, which
     * carry the wheel field that the boot report does not. */
    if (!xhci_control_request(slot_id, 0x21U, HID_SET_PROTOCOL, 1U,
                              info.interface_number, NULL, 0U, 0U, NULL)) {
        log_message(LOG_WARN, "usb_hid_mouse",
                    "HID SET_PROTOCOL(report) failed; assuming report protocol");
    }
    (void)xhci_control_request(slot_id, 0x21U, HID_SET_IDLE, 0U,
                               info.interface_number, NULL, 0U, 0U, NULL);

    if (!xhci_start_interrupt_in(slot_id, interface_number)) {
        log_message(LOG_WARN, "usb_hid_mouse", "xHCI interrupt-IN transfer could not be started");
        return -5;
    }
    log_message(LOG_INFO, "usb_hid_mouse",
                state->layout.has_wheel
                    ? "HID mouse report input enabled; wheel field present"
                    : "HID mouse report input enabled; no wheel field reported");
    return 0;
}

static const npk_device_driver_t mouse_driver = {
    .name = "usb_hid_mouse",
    .ids = mouse_ids,
    .id_count = sizeof(mouse_ids) / sizeof(mouse_ids[0]),
    .probe = usb_generic_mouse_probe
};

int usb_generic_mouse_register_driver(void) {
    return devmgr_register_driver(&mouse_driver);
}

void usb_generic_mouse_receive_report(uint8_t slot_id, uint8_t interface_number,
                                      const uint8_t *report, size_t length) {
    if (!report || !length || !slot_id || slot_id > USB_GENERIC_MOUSE_MAX_SLOTS ||
        interface_number >= USB_GENERIC_MOUSE_MAX_INTERFACES) return;
    usb_mouse_state_t *state = &mouse_states[slot_id][interface_number];
    const usb_mouse_layout_t *layout = &state->layout;
    if (!layout->valid) return;
    if (layout->has_report_id) {
        if (report[0] != layout->report_id) return;
    }

    uint32_t button_bits = 0;
    if (layout->button_count != 0U)
        button_bits = extract_bits(report, length, layout->button_offset,
                                   layout->button_count);
    uint8_t buttons = (uint8_t)(button_bits & 0xffU);

    int32_t dx = layout->has_x
                     ? extract_signed(report, length, layout->x_offset, layout->x_size) : 0;
    int32_t dy = layout->has_y
                     ? -extract_signed(report, length, layout->y_offset, layout->y_size) : 0;
    int32_t wheel = layout->has_wheel
                        ? extract_signed(report, length, layout->wheel_offset,
                                         layout->wheel_size) : 0;

    if (dx != 0) keyboard_enqueue_input_event(NPK_INPUT_EVENT_REL, 0, dx, 0);
    if (dy != 0) keyboard_enqueue_input_event(NPK_INPUT_EVENT_REL, 1, dy, 0);
    if (wheel != 0) {
        keyboard_enqueue_input_event(NPK_INPUT_EVENT_REL, NPK_INPUT_REL_WHEEL, wheel, 0);
        console_request_scroll(wheel);
    }

    uint8_t changed = buttons ^ state->buttons;
    if (changed & 0x01U)
        keyboard_enqueue_input_event(NPK_INPUT_EVENT_KEY, NPK_MOUSE_BUTTON_LEFT,
                                     (buttons & 0x01U) != 0, 0);
    if (changed & 0x02U)
        keyboard_enqueue_input_event(NPK_INPUT_EVENT_KEY, NPK_MOUSE_BUTTON_RIGHT,
                                     (buttons & 0x02U) != 0, 0);
    if (changed & 0x04U)
        keyboard_enqueue_input_event(NPK_INPUT_EVENT_KEY, NPK_MOUSE_BUTTON_MIDDLE,
                                     (buttons & 0x04U) != 0, 0);
    state->buttons = buttons;
}
