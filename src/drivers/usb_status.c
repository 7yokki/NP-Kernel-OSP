#include <npk/usb_status.h>
#include <npk/gop.h>
#include <npk/log.h>
#include <npk/string.h>
#include <npk/timer.h>

#ifndef USB_DEBUG
#define USB_DEBUG 0
#endif

#define STATUS_WIDTH 46U
#define STATUS_COLUMN 2U
#define STATUS_ROW_BASE 0U
#define STATUS_ROW_STEP 2U
#define STATUS_BG 0x000000U
#define STATUS_CONTROLLERS 4U
#define STATUS_PORTS 65U
#define STATUS_DEVICES_SHOWN 2U
#define EVENT_FLASH_TICKS 30U   /* 100 Hz PIT: about 300 ms per report */
#define EVENT_BLINK_TICKS 5U    /* about 50 ms per colour phase */

#define COLOR_TITLE 0xf2f5faU
#define COLOR_OK 0x33ff66U
#define COLOR_BAD 0xff4444U
#define COLOR_WAIT 0x7a7f88U
#define COLOR_FLASH 0xffe000U

enum {
    LINE_TITLE,
    LINE_HANDOFF,
    LINE_INIT,
    LINE_PORT,
    LINE_E1,
    LINE_E2,
    LINE_E3,
    LINE_E4,
    LINE_DEVICE,
    LINE_INTERFACE,
    LINE_KEYBOARD,
    LINE_EVENT,
    LINE_COUNT
};

typedef struct {
    char text[STATUS_WIDTH + 1U];
    uint32_t color;
    bool valid;
    bool dirty;
} status_line_t;

typedef struct {
    char *buf;
    size_t cap;   /* includes the terminating NUL slot */
    size_t len;
} builder_t;

static bool enabled;
static status_line_t lines[LINE_COUNT];
static bool port_seen[STATUS_CONTROLLERS][STATUS_PORTS];
static uint32_t ports_connected;
static uint8_t last_port_controller;
static uint8_t last_port;
static uint32_t device_count;
static uint8_t device_classes[STATUS_DEVICES_SHOWN];
static uint32_t event_count;
static uint64_t event_flash_until;

static void b_char(builder_t *b, char c) {
    if (b->len + 1U < b->cap) b->buf[b->len++] = c;
}

static void b_str(builder_t *b, const char *s) {
    while (*s) b_char(b, *s++);
}

static void b_hex(builder_t *b, uint32_t value, unsigned digits) {
    static const char hex[] = "0123456789ABCDEF";
    for (int i = (int)digits - 1; i >= 0; --i) b_char(b, hex[(value >> (4 * i)) & 0xfU]);
}

static void b_dec(builder_t *b, uint32_t value) {
    char tmp[10];
    unsigned n = 0;
    do {
        tmp[n++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value && n < sizeof(tmp));
    while (n) b_char(b, tmp[--n]);
}

static void builder_init(builder_t *b, char *buf) {
    b->buf = buf;
    b->cap = STATUS_WIDTH + 1U;
    b->len = 0;
}

/* Pads to the fixed width and stores the line only if its content changed. */
static void line_commit(unsigned index, builder_t *b, uint32_t color) {
    while (b->len < STATUS_WIDTH) b->buf[b->len++] = ' ';
    b->buf[STATUS_WIDTH] = '\0';
    status_line_t *line = &lines[index];
    if (line->valid && line->color == color && !strcmp(line->text, b->buf)) return;
    memcpy(line->text, b->buf, STATUS_WIDTH + 1U);
    line->color = color;
    line->valid = true;
    line->dirty = true;
}

/* Completion code as two hex digits; 0xFF marks a command/transfer timeout. */
static void b_cc(builder_t *b, uint8_t cc) {
    if (cc == 0xffU) b_str(b, "timeout");
    else { b_str(b, "0x"); b_hex(b, cc, 2); }
}

static const char *speed_name(uint8_t speed) {
    switch (speed) {
        case 1: return "FS";
        case 2: return "LS";
        case 3: return "HS";
        case 4: return "SS";
        default: return "?";
    }
}

static const char *class_short_name(uint8_t class_code) {
    switch (class_code) {
        case 0x00: return "composite";
        case 0x03: return "HID";
        case 0x09: return "hub";
        default: return "other";
    }
}

static void draw_line(unsigned index) {
    status_line_t *line = &lines[index];
    uint64_t row = STATUS_ROW_BASE + (uint64_t)index * STATUS_ROW_STEP;
    uint64_t columns = gop_columns();
    for (uint64_t c = 0; c < STATUS_WIDTH; ++c) {
        if (STATUS_COLUMN + c >= columns) break;
        gop_draw_cell(STATUS_COLUMN + c, row, (uint8_t)line->text[c], line->color, STATUS_BG);
    }
    line->dirty = false;
}

static void set_handoff(bool ok, const char *text) {
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_str(&b, text);
    line_commit(LINE_HANDOFF, &b, ok ? COLOR_OK : COLOR_BAD);
}

void usb_status_init(void) {
#if defined(USB_DEBUG) && USB_DEBUG == 1
    enabled = true;
    /* Keep the framebuffer free for the status board; serial log stays intact. */
    log_set_console_output_enabled(false);
#else
    enabled = false;
    return;
#endif
    builder_t b;
    char buf[STATUS_WIDTH + 1U];

    builder_init(&b, buf);
    b_str(&b, "NPKernel USB status (USB_DEBUG=1)");
    line_commit(LINE_TITLE, &b, COLOR_TITLE);

    set_handoff(false, "H0 BIOS handoff pending");

    builder_init(&b, buf);
    b_str(&b, "E0 controller init pending");
    line_commit(LINE_INIT, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "P0 no connected xHCI root port");
    line_commit(LINE_PORT, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "E1 Enable Slot not sent yet");
    line_commit(LINE_E1, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "E2 port reset not started");
    line_commit(LINE_E2, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "E3 Address Device not sent yet");
    line_commit(LINE_E3, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "E4 Get Device Descriptor not sent yet");
    line_commit(LINE_E4, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "C-- device class not seen yet");
    line_commit(LINE_DEVICE, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "I-- no interface registered yet");
    line_commit(LINE_INTERFACE, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "KB keyboard driver not bound");
    line_commit(LINE_KEYBOARD, &b, COLOR_WAIT);

    builder_init(&b, buf);
    b_str(&b, "EV no keyboard report yet");
    line_commit(LINE_EVENT, &b, COLOR_WAIT);
}

/* E0: controller init steps 1 regs, 2 DMA, 3 scratchpad, 4 rings, 5 run. */
void usb_status_init_step(uint8_t step, bool ok) {
    static const char *const names[] = { "", "regs", "DMA", "scratchpad", "rings", "run" };
    if (!enabled || step == 0U || step >= sizeof(names) / sizeof(names[0])) return;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    if (ok) {
        b_str(&b, "E0 init step ");
        b_dec(&b, step);
        b_char(&b, ' ');
        b_str(&b, names[step]);
        b_str(&b, " ok");
    } else {
        b_str(&b, "E0 FAILED at step ");
        b_dec(&b, step);
        b_char(&b, ' ');
        b_str(&b, names[step]);
    }
    line_commit(LINE_INIT, &b, ok ? COLOR_OK : COLOR_BAD);
}

void usb_status_handoff(bool os_owned) {
    if (!enabled) return;
    if (os_owned) set_handoff(true, "H1 BIOS handoff done (OS owns xHCI)");
    else set_handoff(false, "H0 BIOS handoff timed out");
}

void usb_status_root_port(uint8_t controller, uint8_t port) {
    if (!enabled || controller >= STATUS_CONTROLLERS || port == 0U || port >= STATUS_PORTS) return;
    last_port_controller = controller;
    last_port = port;
    if (!port_seen[controller][port]) {
        port_seen[controller][port] = true;
        ++ports_connected;
    }
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_str(&b, "P1 root ports connected: ");
    b_dec(&b, ports_connected);
    b_str(&b, " (last ctrl ");
    b_dec(&b, controller);
    b_str(&b, " port ");
    b_dec(&b, port);
    b_char(&b, ')');
    line_commit(LINE_PORT, &b, COLOR_OK);
}

void usb_status_device_class(uint8_t class_code) {
    if (!enabled) return;
    if (device_count < STATUS_DEVICES_SHOWN) device_classes[device_count] = class_code;
    ++device_count;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    for (uint32_t i = 0; i < device_count && i < STATUS_DEVICES_SHOWN; ++i) {
        if (i) b_str(&b, "  ");
        b_char(&b, 'C');
        b_hex(&b, device_classes[i], 2);
        b_char(&b, ' ');
        b_str(&b, class_short_name(device_classes[i]));
    }
    if (device_count > STATUS_DEVICES_SHOWN) {
        b_str(&b, " (+");
        b_dec(&b, device_count - STATUS_DEVICES_SHOWN);
        b_char(&b, ')');
    }
    line_commit(LINE_DEVICE, &b, COLOR_OK);
}

void usb_status_interface(uint8_t class_code, uint8_t subclass, uint8_t protocol) {
    if (!enabled) return;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_char(&b, 'I');
    b_hex(&b, class_code, 2);
    b_char(&b, '/');
    b_hex(&b, subclass, 2);
    b_char(&b, '/');
    b_hex(&b, protocol, 2);
    b_str(&b, " last interface class");
    line_commit(LINE_INTERFACE, &b, COLOR_OK);
}

void usb_status_keyboard_bound(void) {
    if (!enabled) return;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_str(&b, "KB usb_hid_keyboard: bound");
    line_commit(LINE_KEYBOARD, &b, COLOR_OK);
}

void usb_status_event(void) {
    if (!enabled) return;
    ++event_count;
    event_flash_until = timer_ticks() + EVENT_FLASH_TICKS;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_str(&b, "EV keyboard report packets: ");
    b_dec(&b, event_count);
    line_commit(LINE_EVENT, &b, COLOR_OK);
}

void usb_status_poll(void) {
    if (!enabled) return;
    /* Blink the EV line while a report flash window is open; steady green after. */
    if (event_count) {
        uint64_t now = timer_ticks();
        uint32_t color = COLOR_OK;
        if (now < event_flash_until && ((now / EVENT_BLINK_TICKS) & 1U)) color = COLOR_FLASH;
        if (lines[LINE_EVENT].color != color) {
            lines[LINE_EVENT].color = color;
            lines[LINE_EVENT].dirty = true;
        }
    }
    for (unsigned i = 0; i < LINE_COUNT; ++i)
        if (lines[i].dirty) draw_line(i);
}

static void b_hex64(builder_t *b, uint64_t value) {
    b_hex(b, (uint32_t)(value >> 32), 8);
    b_hex(b, (uint32_t)value, 8);
}

/* E1: "E1 ok slot N S=USBSTS CR=CRCR" or "E1 cc=.. S=.. CR=.." (fits 46 columns). */
void usb_status_enable_slot(bool ok, uint8_t cc, uint8_t slot, uint32_t usbsts, uint64_t crcr) {
    if (!enabled) return;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    if (ok) {
        b_str(&b, "E1 ok slot ");
        b_dec(&b, slot);
    } else {
        b_str(&b, "E1 cc=");
        b_cc(&b, cc);
    }
    b_str(&b, " S=");
    b_hex(&b, usbsts, 8);
    b_str(&b, " CR=");
    b_hex64(&b, crcr);
    line_commit(LINE_E1, &b, ok ? COLOR_OK : COLOR_BAD);
}

void usb_status_port_reset(uint8_t controller, uint8_t port, bool performed, bool enabled_after, uint8_t speed) {
    if (!enabled) return;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_str(&b, "E2 ctrl ");
    b_dec(&b, controller);
    b_str(&b, " port ");
    b_dec(&b, port);
    if (!enabled_after) {
        b_str(&b, " reset FAILED PED=0");
    } else {
        b_str(&b, performed ? " reset PED=1 Speed=" : " PED=1 (no reset) Speed=");
        b_str(&b, speed_name(speed));
    }
    line_commit(LINE_E2, &b, enabled_after ? COLOR_OK : COLOR_BAD);
}

void usb_status_address_device(bool ok, uint8_t cc, uint8_t slot) {
    if (!enabled) return;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_str(&b, "E3 Address Device ");
    if (ok) {
        b_str(&b, "ok, slot ");
        b_dec(&b, slot);
    } else {
        b_str(&b, "FAILED cc=");
        b_cc(&b, cc);
    }
    line_commit(LINE_E3, &b, ok ? COLOR_OK : COLOR_BAD);
}

void usb_status_device_descriptor(bool ok, uint8_t cc, uint16_t vendor_id, uint16_t product_id) {
    if (!enabled) return;
    builder_t b;
    char buf[STATUS_WIDTH + 1U];
    builder_init(&b, buf);
    b_str(&b, "E4 Get Device Descriptor ");
    if (ok) {
        b_str(&b, "ok VID:PID=");
        b_hex(&b, vendor_id, 4);
        b_char(&b, ':');
        b_hex(&b, product_id, 4);
    } else {
        b_str(&b, "FAILED cc=");
        b_cc(&b, cc);
    }
    line_commit(LINE_E4, &b, ok ? COLOR_OK : COLOR_BAD);
}
