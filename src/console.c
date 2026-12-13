#include <npk/gop.h>
#include <npk/boot.h>
#include <npk/arch.h>
#include <npk/memory.h>
#include <npk/string.h>

#define CONSOLE_MAX_COLUMNS 320U
#define CONSOLE_MAX_ROWS 80U
#define CONSOLE_HISTORY_ROWS 256U

static uint64_t cursor_x;
static uint32_t foreground = 0xf2f5fa;
static uint32_t background = 0x000000;
static bool using_gop;
static volatile uint16_t *vga_buffer;

static uint16_t vga_cursor_x;
static uint16_t vga_cursor_y;
static uint8_t ansi_state;
static char ansi_sequence[16];
static size_t ansi_length;

/* Text grid backing the scrollable log view: every visible row plus a
 * bounded history ring of older rows. Cells hold codepoints only; rows are
 * re-rendered with the current foreground/background colours. */
static uint32_t cell_grid[(CONSOLE_MAX_ROWS + CONSOLE_HISTORY_ROWS) * CONSOLE_MAX_COLUMNS];
static uint64_t grid_stride;
static uint64_t grid_total_rows;
static uint64_t grid_first_row;
static uint64_t grid_cursor_row;
static uint64_t grid_viewport_top;
static uint64_t grid_view_top;
static bool grid_ready;
static bool view_follows = true;
static volatile int32_t pending_scroll;

static void vga_putc_fallback(char c);

static uint32_t *grid_row_cells(uint64_t row) {
    return &cell_grid[(row % grid_total_rows) * grid_stride];
}

static void grid_clear_row(uint64_t row) {
    memset(grid_row_cells(row), 0, (size_t)(grid_stride * sizeof(uint32_t)));
}

static bool grid_row_visible(uint64_t row) {
    return view_follows && row >= grid_view_top &&
           row - grid_view_top < gop_rows();
}

static void grid_advance_row(void) {
    ++grid_cursor_row;
    if (grid_cursor_row - grid_first_row >= grid_total_rows) {
        grid_clear_row(grid_first_row);
        ++grid_first_row;
    }
    grid_clear_row(grid_cursor_row);
    if (grid_cursor_row - grid_viewport_top >= gop_rows()) {
        ++grid_viewport_top;
        if (view_follows) {
            grid_view_top = grid_viewport_top;
            gop_scroll_rows(1, background);
        }
    }
}

static void grid_put(uint32_t cp) {
    if (!grid_ready || cursor_x >= grid_stride) return;
    grid_row_cells(grid_cursor_row)[cursor_x] = cp;
    if (grid_row_visible(grid_cursor_row))
        gop_draw_cell(cursor_x, grid_cursor_row - grid_view_top, cp, foreground, background);
}

static void draw_codepoint(uint32_t cp) {
    if (!using_gop) {
        if (cp < 128) vga_putc_fallback((char)cp);
        return;
    }
    if (!grid_ready || grid_stride == 0 || gop_rows() == 0) return;

    if (cp == '\n') {
        cursor_x = 0;
        grid_advance_row();
    } else if (cp == '\r') {
        cursor_x = 0;
    } else if (cp == '\t') {
        uint64_t spaces = 8 - (cursor_x & 7ULL);
        for (uint64_t i = 0; i < spaces; ++i) {
            draw_codepoint(' ');
            if (cursor_x == 0) break;
        }
    } else if (cp == '\b') {
        if (cursor_x != 0) {
            --cursor_x;
            grid_put(' ');
        }
    } else {
        grid_put(cp);
        ++cursor_x;
        if (cursor_x >= grid_stride) {
            cursor_x = 0;
            grid_advance_row();
        }
    }
}

void console_init(void) {
    vga_buffer = (volatile uint16_t *)phys_to_virt(0xb8000);
    using_gop = gop_init();
    cursor_x = 0;
    vga_cursor_x = vga_cursor_y = 0;
    grid_stride = using_gop ? gop_columns() : 0;
    if (grid_stride > CONSOLE_MAX_COLUMNS) grid_stride = CONSOLE_MAX_COLUMNS;
    grid_ready = using_gop && grid_stride != 0 && gop_rows() != 0 &&
                 gop_rows() <= CONSOLE_MAX_ROWS;
    grid_total_rows = (grid_ready ? gop_rows() : 0) + CONSOLE_HISTORY_ROWS;
    grid_first_row = grid_cursor_row = 0;
    grid_viewport_top = grid_view_top = 0;
    view_follows = true;
    pending_scroll = 0;
    if (grid_ready) memset(cell_grid, 0, sizeof(cell_grid));
    if (using_gop) gop_clear(background);
}

void console_clear(void) {
    cursor_x = 0;
    vga_cursor_x = vga_cursor_y = 0;
    ansi_state = 0;
    ansi_length = 0;
    grid_first_row = grid_cursor_row = 0;
    grid_viewport_top = grid_view_top = 0;
    view_follows = true;
    pending_scroll = 0;
    if (grid_ready) memset(cell_grid, 0, sizeof(cell_grid));
    if (using_gop) gop_clear(background);
}

void console_request_scroll(int32_t rows) {
    pending_scroll += rows;
}

static void console_redraw_view(void) {
    if (!grid_ready) return;
    uint64_t rows = gop_rows();
    for (uint64_t y = 0; y < rows; ++y) {
        uint64_t absolute = grid_view_top + y;
        bool valid = absolute >= grid_first_row && absolute <= grid_cursor_row;
        const uint32_t *cells = valid ? grid_row_cells(absolute) : NULL;
        for (uint64_t x = 0; x < grid_stride; ++x) {
            uint32_t cp = cells ? cells[x] : 0;
            gop_draw_cell(x, y, cp ? cp : ' ', foreground, background);
        }
    }
}

void console_scroll(int32_t rows) {
    if (!grid_ready || rows == 0) return;
    if (rows > 0) {
        uint64_t available = grid_view_top > grid_first_row
                                 ? grid_view_top - grid_first_row : 0;
        uint64_t step = (uint64_t)rows < available ? (uint64_t)rows : available;
        if (step == 0) return;
        grid_view_top -= step;
        view_follows = false;
    } else {
        uint64_t available = grid_viewport_top - grid_view_top;
        uint64_t wanted = (uint64_t)(-(rows + 1)) + 1U;
        uint64_t step = wanted < available ? wanted : available;
        if (step == 0) return;
        grid_view_top += step;
        if (grid_view_top == grid_viewport_top) view_follows = true;
    }
    console_redraw_view();
}

void console_poll(void) {
    int32_t delta = pending_scroll;
    pending_scroll = 0;
    if (delta != 0) console_scroll(delta);
}

void console_set_color(uint32_t fg, uint32_t bg) {
    foreground = fg;
    background = bg;
}

void console_putc(char c) { draw_codepoint((uint8_t)c); }

void console_write_n(const char *s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        uint8_t c = (uint8_t)s[i];
        if (ansi_state == 0 && c == 0x1b) { ansi_state = 1; continue; }
        if (ansi_state == 1) {
            ansi_state = c == '[' ? 2 : 0;
            ansi_length = 0;
            continue;
        }
        if (ansi_state == 2) {
            if (c >= 0x40 && c <= 0x7e) {
                ansi_sequence[ansi_length] = '\0';
                if (c == 'J' && strcmp(ansi_sequence, "2") == 0) console_clear();
                else if (c == 'H' && (ansi_length == 0 || strcmp(ansi_sequence, "1;1") == 0))
                    cursor_x = 0;
                else if (c == 'K' && grid_ready) {
                    for (uint64_t x = cursor_x; x < grid_stride; ++x) {
                        grid_row_cells(grid_cursor_row)[x] = 0;
                        if (grid_row_visible(grid_cursor_row))
                            gop_draw_cell(x, grid_cursor_row - grid_view_top, ' ',
                                          foreground, background);
                    }
                }
                ansi_state = 0;
                ansi_length = 0;
                continue;
            }
            if (ansi_length + 1 < sizeof(ansi_sequence)) ansi_sequence[ansi_length++] = (char)c;
            else { ansi_state = 0; ansi_length = 0; }
            continue;
        }
        uint32_t cp = c;
        size_t consumed = 1;
        if ((c & 0xe0) == 0xc0 && i + 1 < n && ((uint8_t)s[i + 1] & 0xc0) == 0x80) {
            cp = ((uint32_t)(c & 0x1f) << 6) | ((uint8_t)s[i + 1] & 0x3f);
            consumed = 2;
        } else if ((c & 0xf0) == 0xe0 && i + 2 < n &&
                   ((uint8_t)s[i + 1] & 0xc0) == 0x80 && ((uint8_t)s[i + 2] & 0xc0) == 0x80) {
            cp = ((uint32_t)(c & 0x0f) << 12) |
                 ((uint32_t)((uint8_t)s[i + 1] & 0x3f) << 6) |
                 ((uint8_t)s[i + 2] & 0x3f);
            consumed = 3;
        } else if ((c & 0xf8) == 0xf0 && i + 3 < n &&
                   ((uint8_t)s[i + 1] & 0xc0) == 0x80 &&
                   ((uint8_t)s[i + 2] & 0xc0) == 0x80 &&
                   ((uint8_t)s[i + 3] & 0xc0) == 0x80) {
            cp = ((uint32_t)(c & 7) << 18) |
                 ((uint32_t)((uint8_t)s[i + 1] & 0x3f) << 12) |
                 ((uint32_t)((uint8_t)s[i + 2] & 0x3f) << 6) |
                 ((uint8_t)s[i + 3] & 0x3f);
            consumed = 4;
        }
        draw_codepoint(cp);
        i += consumed - 1;
    }
}

void console_write(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    console_write_n(s, n);
}

void console_write_u64(uint64_t value, unsigned base) {
    char buffer[32];
    const char *digits = "0123456789abcdef";
    size_t i = 0;
    if (value == 0) { console_putc('0'); return; }
    while (value) { buffer[i++] = digits[value % base]; value /= base; }
    while (i) console_putc(buffer[--i]);
}

void console_write_hex(uint64_t value) {
    console_write("0x");
    console_write_u64(value, 16);
}

void console_write_i64(int64_t value) {
    if (value < 0) { console_putc('-'); console_write_u64((uint64_t)(-(value + 1)) + 1, 10); }
    else console_write_u64((uint64_t)value, 10);
}

static void vga_putc_fallback(char c) {
    if (c == '\n') { vga_cursor_x = 0; ++vga_cursor_y; }
    else if (c == '\r') vga_cursor_x = 0;
    else if (c == '\b') {
        if (vga_cursor_x != 0) --vga_cursor_x;
        vga_buffer[vga_cursor_y * 80 + vga_cursor_x] = 0x0720;
    } else if (c == '\t') {
        vga_cursor_x = (vga_cursor_x + 8) & ~7U;
    } else {
        vga_buffer[vga_cursor_y * 80 + vga_cursor_x] = (uint16_t)(0x07 << 8) | (uint8_t)c;
        ++vga_cursor_x;
    }
    if (vga_cursor_x >= 80) { vga_cursor_x = 0; ++vga_cursor_y; }
    if (vga_cursor_y >= 25) vga_cursor_y = 0;
}
