#include <npk/arch.h>
#include <npk/console.h>
#include <npk/keyboard.h>
#include <npk/log.h>
#include <npk/mouse.h>

#define PS2_STATUS 0x64U
#define PS2_COMMAND 0x64U
#define PS2_DATA 0x60U
#define PS2_STATUS_OUTPUT_FULL 0x01U
#define PS2_STATUS_INPUT_FULL 0x02U
#define PS2_COMMAND_WRITE_AUX 0xd4U
#define PS2_MOUSE_ENABLE 0xf4U
#define PS2_MOUSE_SET_SAMPLE_RATE 0xf3U
#define PS2_MOUSE_GET_ID 0xf2U
#define PS2_MOUSE_ACK 0xfau
#define PS2_MOUSE_ID_WHEEL 0x03U
#define PS2_MOUSE_ID_WHEEL5 0x04U
#define NPK_INPUT_REL_WHEEL 8U

static bool ready;
static bool wheel_mode;
static uint8_t packet[4];
static uint8_t packet_index;
static uint8_t button_state;

static bool wait_input_clear(void) {
    for (uint32_t spin = 0; spin < 100000U; ++spin)
        if ((inb(PS2_STATUS) & PS2_STATUS_INPUT_FULL) == 0) return true;
    return false;
}

static bool wait_output_full(void) {
    for (uint32_t spin = 0; spin < 100000U; ++spin)
        if ((inb(PS2_STATUS) & PS2_STATUS_OUTPUT_FULL) != 0) return true;
    return false;
}

static bool mouse_write(uint8_t byte) {
    if (!wait_input_clear()) return false;
    outb(PS2_COMMAND, PS2_COMMAND_WRITE_AUX);
    if (!wait_input_clear()) return false;
    outb(PS2_DATA, byte);
    if (!wait_output_full()) return false;
    return inb(PS2_DATA) == PS2_MOUSE_ACK;
}

static bool mouse_read(uint8_t *value) {
    if (!value || !wait_output_full()) return false;
    *value = inb(PS2_DATA);
    return true;
}

static bool mouse_set_sample_rate(uint8_t rate) {
    return mouse_write(PS2_MOUSE_SET_SAMPLE_RATE) && mouse_write(rate);
}

/* IntelliMouse detection: the standard 200/100/80 sample-rate knock makes a
 * wheel mouse report ID 3/4 through GET_ID and switch to 4-byte packets. */
static bool mouse_enable_wheel_mode(void) {
    if (!mouse_set_sample_rate(200) || !mouse_set_sample_rate(100) ||
        !mouse_set_sample_rate(80)) return false;
    if (!mouse_write(PS2_MOUSE_GET_ID)) return false;
    uint8_t id = 0;
    if (!mouse_read(&id)) return false;
    if (id != PS2_MOUSE_ID_WHEEL && id != PS2_MOUSE_ID_WHEEL5) return false;
    return mouse_set_sample_rate(100);
}

void mouse_init(void) {
    ready = false;
    wheel_mode = false;
    packet_index = 0;
    button_state = 0;
    /* The controller may not expose an auxiliary port on all firmware paths;
     * failure is non-fatal and leaves keyboard/text input available. */
    wheel_mode = mouse_enable_wheel_mode();
    if (!mouse_write(PS2_MOUSE_ENABLE)) {
        log_message(LOG_WARN, "mouse", "PS/2 auxiliary device unavailable; pointer events disabled");
        return;
    }
    ready = true;
    if (wheel_mode)
        log_message(LOG_INFO, "mouse", "PS/2 IntelliMouse four-byte wheel packets enabled");
    else
        log_message(LOG_INFO, "mouse", "PS/2 three-byte pointer events enabled");
}

bool mouse_ready(void) { return ready; }

void mouse_irq(void) {
    if (!ready) {
        (void)inb(PS2_DATA);
        return;
    }
    uint8_t value = inb(PS2_DATA);
    if (packet_index == 0 && (value & 0x08U) == 0) return;
    packet[packet_index++] = value;
    uint8_t packet_size = wheel_mode ? 4U : 3U;
    if (packet_index != packet_size) return;
    packet_index = 0;
    uint8_t buttons = packet[0] & 0x07U;
    int32_t dx = (int8_t)packet[1];
    int32_t dy = -(int8_t)packet[2];
    if ((packet[0] & 0xc0U) == 0) {
        if (dx != 0) keyboard_enqueue_input_event(NPK_INPUT_EVENT_REL, 0, dx, 0);
        if (dy != 0) keyboard_enqueue_input_event(NPK_INPUT_EVENT_REL, 1, dy, 0);
    }
    if (wheel_mode) {
        int32_t wheel = (int8_t)(packet[3] & 0x0fU);
        if (wheel & 0x08) wheel -= 16;
        if (wheel != 0) {
            keyboard_enqueue_input_event(NPK_INPUT_EVENT_REL, NPK_INPUT_REL_WHEEL, wheel, 0);
            console_request_scroll(wheel);
        }
    }
    uint8_t changed = buttons ^ button_state;
    if (changed & 0x01U) keyboard_enqueue_input_event(NPK_INPUT_EVENT_KEY, NPK_MOUSE_BUTTON_LEFT,
                                                       (buttons & 0x01U) != 0, 0);
    if (changed & 0x02U) keyboard_enqueue_input_event(NPK_INPUT_EVENT_KEY, NPK_MOUSE_BUTTON_RIGHT,
                                                       (buttons & 0x02U) != 0, 0);
    if (changed & 0x04U) keyboard_enqueue_input_event(NPK_INPUT_EVENT_KEY, NPK_MOUSE_BUTTON_MIDDLE,
                                                       (buttons & 0x04U) != 0, 0);
    button_state = buttons;
}
