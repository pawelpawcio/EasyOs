/*
 * easyOs - framebuffer text console (Limine framebuffer backend).
 *
 * The console keeps a text cell buffer next to the pixels so that colours,
 * cursor repainting and scrolling stay consistent without needing any heap.
 */
#include <easyos/console.h>
#include <easyos/string.h>

#include "font8x8.h"

#define CONSOLE_MAX_COLUMNS 200u
#define CONSOLE_MAX_ROWS    100u
#define CONSOLE_GLYPH_WIDTH  8u
#define CONSOLE_GLYPH_HEIGHT 8u
#define CONSOLE_TAB_WIDTH    4u

struct console_cell {
    uint32_t fg_pixel;
    uint32_t bg_pixel;
    uint8_t character;
};

struct console_state {
    bool ready;
    bool cursor_visible;

    uintptr_t framebuffer;
    uint64_t width;
    uint64_t height;
    uint64_t pitch;
    uint16_t bpp;
    uint8_t bytes_per_pixel;

    uint8_t red_mask_size;
    uint8_t red_mask_shift;
    uint8_t green_mask_size;
    uint8_t green_mask_shift;
    uint8_t blue_mask_size;
    uint8_t blue_mask_shift;

    size_t columns;
    size_t rows;
    size_t cursor_row;
    size_t cursor_column;

    size_t scale;
    size_t cell_width;
    size_t cell_height;

    uint32_t fg_rgb;
    uint32_t bg_rgb;
    uint32_t fg_pixel;
    uint32_t bg_pixel;

    struct console_cell cells[CONSOLE_MAX_ROWS][CONSOLE_MAX_COLUMNS];
};

static struct console_state g_console;

static uint32_t channel_to_pixel(uint8_t value, uint8_t mask_size, uint8_t mask_shift) {
    if (mask_size == 0) {
        return 0;
    }
    uint64_t maximum = (((uint64_t)1 << mask_size) - 1u);
    return (uint32_t)((((uint64_t)value * maximum) / 255u) << mask_shift);
}

static uint32_t rgb_to_pixel(uint32_t rgb) {
    uint8_t red = (uint8_t)((rgb >> 16) & 0xFFu);
    uint8_t green = (uint8_t)((rgb >> 8) & 0xFFu);
    uint8_t blue = (uint8_t)(rgb & 0xFFu);

    return channel_to_pixel(red, g_console.red_mask_size, g_console.red_mask_shift)
         | channel_to_pixel(green, g_console.green_mask_size, g_console.green_mask_shift)
         | channel_to_pixel(blue, g_console.blue_mask_size, g_console.blue_mask_shift);
}

static void fill_rect(size_t x, size_t y, size_t width, size_t height, uint32_t pixel) {
    if (!g_console.ready || width == 0 || height == 0) {
        return;
    }
    if (x >= (size_t)g_console.width || y >= (size_t)g_console.height) {
        return;
    }
    if (x + width > (size_t)g_console.width) {
        width = (size_t)g_console.width - x;
    }
    if (y + height > (size_t)g_console.height) {
        height = (size_t)g_console.height - y;
    }

    for (size_t row = 0; row < height; row++) {
        uint8_t *line = (uint8_t *)(g_console.framebuffer + (uint64_t)(y + row) * g_console.pitch);

        switch (g_console.bpp) {
            case 32: {
                volatile uint32_t *out = (volatile uint32_t *)(line + x * 4u);
                for (size_t column = 0; column < width; column++) {
                    out[column] = pixel;
                }
                break;
            }
            case 24: {
                volatile uint8_t *out = line + x * 3u;
                uint8_t blue = (uint8_t)(pixel & 0xFFu);
                uint8_t green = (uint8_t)((pixel >> 8) & 0xFFu);
                uint8_t red = (uint8_t)((pixel >> 16) & 0xFFu);
                for (size_t column = 0; column < width; column++) {
                    out[0] = blue;
                    out[1] = green;
                    out[2] = red;
                    out += 3;
                }
                break;
            }
            case 16: {
                volatile uint16_t *out = (volatile uint16_t *)(line + x * 2u);
                for (size_t column = 0; column < width; column++) {
                    out[column] = (uint16_t)pixel;
                }
                break;
            }
            default:
                break;
        }
    }
}

static struct console_cell *cell_at(size_t row, size_t column) {
    return &g_console.cells[row][column];
}

static void draw_cell(size_t row, size_t column) {
    const struct console_cell *cell = cell_at(row, column);
    size_t origin_x = column * g_console.cell_width;
    size_t origin_y = row * g_console.cell_height;

    fill_rect(origin_x, origin_y, g_console.cell_width, g_console.cell_height, cell->bg_pixel);

    unsigned char character = cell->character;
    if (character < 0x20u || character > 0x7Eu) {
        character = '?';
    }
    const unsigned char *glyph = console_font8x8[character & 0x7Fu];

    for (size_t gy = 0; gy < CONSOLE_GLYPH_HEIGHT; gy++) {
        unsigned char bits = glyph[gy];
        if (bits == 0) {
            continue;
        }
        for (size_t gx = 0; gx < CONSOLE_GLYPH_WIDTH; gx++) {
            /* font8x8 stores the leftmost pixel in bit 0. */
            if ((bits & (1u << gx)) != 0) {
                fill_rect(origin_x + gx * g_console.scale,
                          origin_y + gy * g_console.scale,
                          g_console.scale,
                          g_console.scale,
                          cell->fg_pixel);
            }
        }
    }
}

static void draw_cursor(void) {
    if (!g_console.ready || !g_console.cursor_visible) {
        return;
    }
    size_t x = g_console.cursor_column * g_console.cell_width;
    size_t y = g_console.cursor_row * g_console.cell_height;
    size_t thickness = g_console.scale;
    if (thickness > g_console.cell_height) {
        thickness = g_console.cell_height;
    }
    fill_rect(x,
              y + g_console.cell_height - thickness,
              g_console.cell_width,
              thickness,
              g_console.fg_pixel);
}

/* Repaint the cell under the cursor, which removes the underline. */
static void erase_cursor(void) {
    if (g_console.ready && g_console.cursor_visible) {
        draw_cell(g_console.cursor_row, g_console.cursor_column);
    }
}

static void scroll_up(void) {
    size_t rows = g_console.rows;
    size_t columns = g_console.columns;

    if (rows > 1) {
        memmove(&g_console.cells[0][0],
                &g_console.cells[1][0],
                (rows - 1u) * sizeof(g_console.cells[0]));
    }
    for (size_t column = 0; column < columns; column++) {
        struct console_cell *cell = &g_console.cells[rows - 1u][column];
        cell->character = ' ';
        cell->fg_pixel = g_console.fg_pixel;
        cell->bg_pixel = g_console.bg_pixel;
    }

    if (rows > 1) {
        size_t bytes = (rows - 1u) * g_console.cell_height * (size_t)g_console.pitch;
        memmove((void *)g_console.framebuffer,
                (const void *)(g_console.framebuffer + (uint64_t)g_console.cell_height * g_console.pitch),
                bytes);
    }
    fill_rect(0,
              (rows - 1u) * g_console.cell_height,
              (size_t)g_console.width,
              g_console.cell_height,
              g_console.bg_pixel);

    g_console.cursor_row = rows - 1u;
    g_console.cursor_column = 0;
}

bool console_init(const struct limine_framebuffer *framebuffer) {
    memset(&g_console, 0, sizeof(g_console));

    if (framebuffer == NULL || framebuffer->address == NULL) {
        return false;
    }
    if (framebuffer->width == 0 || framebuffer->height == 0) {
        return false;
    }
    if (framebuffer->memory_model != LIMINE_FRAMEBUFFER_RGB) {
        return false;
    }
    if (framebuffer->bpp != 16 && framebuffer->bpp != 24 && framebuffer->bpp != 32) {
        return false;
    }
    if (framebuffer->red_mask_size == 0 || framebuffer->green_mask_size == 0 || framebuffer->blue_mask_size == 0) {
        return false;
    }
    if (framebuffer->red_mask_size > 32 || framebuffer->green_mask_size > 32 || framebuffer->blue_mask_size > 32) {
        return false;
    }
    if ((size_t)framebuffer->red_mask_shift + framebuffer->red_mask_size > framebuffer->bpp
     || (size_t)framebuffer->green_mask_shift + framebuffer->green_mask_size > framebuffer->bpp
     || (size_t)framebuffer->blue_mask_shift + framebuffer->blue_mask_size > framebuffer->bpp) {
        return false;
    }

    size_t bytes_per_pixel = framebuffer->bpp / 8u;
    if (framebuffer->pitch < framebuffer->width * bytes_per_pixel) {
        return false;
    }

    /*
     * Pick a font scale that is readable (at least 80x25 cells) and does not
     * exceed the compile-time cell buffer. 8x8 glyphs scaled 2x or 3x look good
     * on common 1280x800 / 1920x1080 framebuffers.
     */
    size_t scale = 1;
    while (framebuffer->width / (CONSOLE_GLYPH_WIDTH * (scale + 1u)) >= 80u
        && framebuffer->height / (CONSOLE_GLYPH_HEIGHT * (scale + 1u)) >= 25u) {
        scale++;
    }
    while (framebuffer->width / (CONSOLE_GLYPH_WIDTH * scale) > CONSOLE_MAX_COLUMNS
        || framebuffer->height / (CONSOLE_GLYPH_HEIGHT * scale) > CONSOLE_MAX_ROWS) {
        scale++;
        if (scale > 64u) {
            return false;
        }
    }

    size_t columns = (size_t)(framebuffer->width / (CONSOLE_GLYPH_WIDTH * scale));
    size_t rows = (size_t)(framebuffer->height / (CONSOLE_GLYPH_HEIGHT * scale));
    if (columns == 0 || rows == 0 || columns > CONSOLE_MAX_COLUMNS || rows > CONSOLE_MAX_ROWS) {
        return false;
    }

    g_console.framebuffer = (uintptr_t)framebuffer->address;
    g_console.width = framebuffer->width;
    g_console.height = framebuffer->height;
    g_console.pitch = framebuffer->pitch;
    g_console.bpp = framebuffer->bpp;
    g_console.bytes_per_pixel = (uint8_t)bytes_per_pixel;
    g_console.red_mask_size = framebuffer->red_mask_size;
    g_console.red_mask_shift = framebuffer->red_mask_shift;
    g_console.green_mask_size = framebuffer->green_mask_size;
    g_console.green_mask_shift = framebuffer->green_mask_shift;
    g_console.blue_mask_size = framebuffer->blue_mask_size;
    g_console.blue_mask_shift = framebuffer->blue_mask_shift;

    g_console.columns = columns;
    g_console.rows = rows;
    g_console.scale = scale;
    g_console.cell_width = CONSOLE_GLYPH_WIDTH * scale;
    g_console.cell_height = CONSOLE_GLYPH_HEIGHT * scale;
    g_console.cursor_visible = true;

    g_console.fg_rgb = CONSOLE_DEFAULT_FOREGROUND;
    g_console.bg_rgb = CONSOLE_DEFAULT_BACKGROUND;
    g_console.fg_pixel = rgb_to_pixel(g_console.fg_rgb);
    g_console.bg_pixel = rgb_to_pixel(g_console.bg_rgb);

    /* console_clear() needs ready == true. */
    g_console.ready = true;
    console_clear();
    return true;
}

bool console_is_ready(void) {
    return g_console.ready;
}

void console_clear(void) {
    if (!g_console.ready) {
        return;
    }

    for (size_t row = 0; row < g_console.rows; row++) {
        for (size_t column = 0; column < g_console.columns; column++) {
            struct console_cell *cell = &g_console.cells[row][column];
            cell->character = ' ';
            cell->fg_pixel = g_console.fg_pixel;
            cell->bg_pixel = g_console.bg_pixel;
        }
    }

    fill_rect(0, 0, (size_t)g_console.width, (size_t)g_console.height, g_console.bg_pixel);
    g_console.cursor_row = 0;
    g_console.cursor_column = 0;
    draw_cursor();
}

void console_putc(char character) {
    if (!g_console.ready) {
        return;
    }

    unsigned char value = (unsigned char)character;

    switch (value) {
        case '\n':
            erase_cursor();
            g_console.cursor_column = 0;
            g_console.cursor_row++;
            if (g_console.cursor_row >= g_console.rows) {
                scroll_up();
            }
            draw_cursor();
            return;

        case '\r':
            erase_cursor();
            g_console.cursor_column = 0;
            draw_cursor();
            return;

        case '\t': {
            size_t spaces = CONSOLE_TAB_WIDTH - (g_console.cursor_column % CONSOLE_TAB_WIDTH);
            for (size_t i = 0; i < spaces; i++) {
                console_putc(' ');
            }
            return;
        }

        case '\b':
            erase_cursor();
            if (g_console.cursor_column > 0) {
                g_console.cursor_column--;
                struct console_cell *cell = cell_at(g_console.cursor_row, g_console.cursor_column);
                cell->character = ' ';
                cell->fg_pixel = g_console.fg_pixel;
                cell->bg_pixel = g_console.bg_pixel;
                draw_cell(g_console.cursor_row, g_console.cursor_column);
            }
            draw_cursor();
            return;

        case '\f':
            console_clear();
            return;

        default:
            break;
    }

    /* Only printable 7-bit ASCII is rendered; bytes >= 0x80 show up as '?'. */
    if (value < 0x20u || value == 0x7Fu) {
        return;
    }

    erase_cursor();

    struct console_cell *cell = cell_at(g_console.cursor_row, g_console.cursor_column);
    cell->character = value;
    cell->fg_pixel = g_console.fg_pixel;
    cell->bg_pixel = g_console.bg_pixel;
    draw_cell(g_console.cursor_row, g_console.cursor_column);

    g_console.cursor_column++;
    if (g_console.cursor_column >= g_console.columns) {
        g_console.cursor_column = 0;
        g_console.cursor_row++;
    }
    if (g_console.cursor_row >= g_console.rows) {
        scroll_up();
    }

    draw_cursor();
}

void console_write(const char *text) {
    if (text == NULL) {
        return;
    }
    while (*text != '\0') {
        console_putc(*text++);
    }
}

void console_write_line(const char *text) {
    if (text != NULL) {
        console_write(text);
    }
    console_putc('\n');
}

void console_newline(void) {
    console_putc('\n');
}

void console_backspace(void) {
    console_putc('\b');
}

void console_set_colors(uint32_t foreground, uint32_t background) {
    if (!g_console.ready) {
        return;
    }
    erase_cursor();
    g_console.fg_rgb = foreground & 0x00FFFFFFu;
    g_console.bg_rgb = background & 0x00FFFFFFu;
    g_console.fg_pixel = rgb_to_pixel(g_console.fg_rgb);
    g_console.bg_pixel = rgb_to_pixel(g_console.bg_rgb);
    draw_cursor();
}

void console_reset_colors(void) {
    console_set_colors(CONSOLE_DEFAULT_FOREGROUND, CONSOLE_DEFAULT_BACKGROUND);
}

uint32_t console_get_foreground(void) {
    return g_console.fg_rgb;
}

uint32_t console_get_background(void) {
    return g_console.bg_rgb;
}

void console_set_cursor(size_t row, size_t column) {
    if (!g_console.ready) {
        return;
    }
    erase_cursor();
    g_console.cursor_row = row < g_console.rows ? row : g_console.rows - 1u;
    g_console.cursor_column = column < g_console.columns ? column : g_console.columns - 1u;
    draw_cursor();
}

void console_get_cursor(size_t *row, size_t *column) {
    if (row != NULL) {
        *row = g_console.cursor_row;
    }
    if (column != NULL) {
        *column = g_console.cursor_column;
    }
}

void console_set_cursor_visible(bool visible) {
    if (!g_console.ready || g_console.cursor_visible == visible) {
        return;
    }
    if (!visible) {
        erase_cursor();
    }
    g_console.cursor_visible = visible;
    if (visible) {
        draw_cursor();
    }
}

size_t console_columns(void) {
    return g_console.ready ? g_console.columns : 0;
}

size_t console_rows(void) {
    return g_console.ready ? g_console.rows : 0;
}

size_t console_cell_width(void) {
    return g_console.ready ? g_console.cell_width : 0;
}

size_t console_cell_height(void) {
    return g_console.ready ? g_console.cell_height : 0;
}

/* ------------------------------------------------------------------------- */
/* Mini printf                                                               */
/* ------------------------------------------------------------------------- */

enum length_modifier {
    LENGTH_DEFAULT = 0,
    LENGTH_LONG,
    LENGTH_LONG_LONG,
    LENGTH_SIZE
};

static void emit_repeat(char character, int count, int *written) {
    while (count-- > 0) {
        console_putc(character);
        (*written)++;
    }
}

static void emit_string(const char *text, int count, int *written) {
    while (count-- > 0) {
        console_putc(*text++);
        (*written)++;
    }
}

int console_vprintf(const char *format, va_list arguments) {
    int written = 0;
    if (format == NULL) {
        return 0;
    }

    for (const char *cursor = format; *cursor != '\0'; cursor++) {
        if (*cursor != '%') {
            console_putc(*cursor);
            written++;
            continue;
        }

        cursor++;
        if (*cursor == '\0') {
            console_putc('%');
            written++;
            break;
        }
        if (*cursor == '%') {
            console_putc('%');
            written++;
            continue;
        }

        bool left_aligned = false;
        bool zero_padded = false;
        while (*cursor == '-' || *cursor == '0') {
            if (*cursor == '-') {
                left_aligned = true;
            } else {
                zero_padded = true;
            }
            cursor++;
        }

        int width = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            if (width < 512) {
                width = width * 10 + (*cursor - '0');
            }
            cursor++;
        }
        if (width > 512) {
            width = 512;
        }

        enum length_modifier length = LENGTH_DEFAULT;
        if (*cursor == 'l') {
            cursor++;
            if (*cursor == 'l') {
                length = LENGTH_LONG_LONG;
                cursor++;
            } else {
                length = LENGTH_LONG;
            }
        } else if (*cursor == 'z') {
            length = LENGTH_SIZE;
            cursor++;
        } else if (*cursor == 'h') {
            cursor++;
            if (*cursor == 'h') {
                cursor++;
            }
        }

        if (*cursor == '\0') {
            console_putc('%');
            written++;
            break;
        }

        char specifier = *cursor;

        if (specifier == 's') {
            const char *text = va_arg(arguments, const char *);
            if (text == NULL) {
                text = "(null)";
            }
            size_t length_value = strlen(text);
            int text_length = (length_value > 100000u) ? 100000 : (int)length_value;
            int padding = width > text_length ? width - text_length : 0;
            if (!left_aligned) {
                emit_repeat(' ', padding, &written);
            }
            emit_string(text, text_length, &written);
            if (left_aligned) {
                emit_repeat(' ', padding, &written);
            }
            continue;
        }

        if (specifier == 'c') {
            char value = (char)va_arg(arguments, int);
            int padding = width > 1 ? width - 1 : 0;
            if (!left_aligned) {
                emit_repeat(' ', padding, &written);
            }
            console_putc(value);
            written++;
            if (left_aligned) {
                emit_repeat(' ', padding, &written);
            }
            continue;
        }

        const bool is_pointer = (specifier == 'p');
        const bool is_signed = (specifier == 'd' || specifier == 'i');
        const bool is_hex = (specifier == 'x' || specifier == 'X' || is_pointer);
        if (!is_pointer && !is_signed && specifier != 'u' && !is_hex) {
            console_putc('%');
            console_putc(specifier);
            written += 2;
            continue;
        }

        uint64_t value = 0;
        bool negative = false;

        if (is_pointer) {
            value = (uint64_t)(uintptr_t)va_arg(arguments, void *);
        } else if (is_signed) {
            int64_t signed_value;
            switch (length) {
                case LENGTH_LONG:
                    signed_value = (int64_t)va_arg(arguments, long);
                    break;
                case LENGTH_LONG_LONG:
                    signed_value = (int64_t)va_arg(arguments, long long);
                    break;
                case LENGTH_SIZE:
                    signed_value = (int64_t)va_arg(arguments, ptrdiff_t);
                    break;
                case LENGTH_DEFAULT:
                default:
                    signed_value = (int64_t)va_arg(arguments, int);
                    break;
            }
            if (signed_value < 0) {
                negative = true;
                /* Avoid signed overflow for the most negative value. */
                value = (uint64_t)(-(signed_value + 1)) + 1u;
            } else {
                value = (uint64_t)signed_value;
            }
        } else {
            switch (length) {
                case LENGTH_LONG:
                    value = (uint64_t)va_arg(arguments, unsigned long);
                    break;
                case LENGTH_LONG_LONG:
                    value = (uint64_t)va_arg(arguments, unsigned long long);
                    break;
                case LENGTH_SIZE:
                    value = (uint64_t)va_arg(arguments, size_t);
                    break;
                case LENGTH_DEFAULT:
                default:
                    value = (uint64_t)va_arg(arguments, unsigned int);
                    break;
            }
        }

        const char *alphabet = (specifier == 'X')
            ? "0123456789ABCDEF"
            : "0123456789abcdef";
        char digits[32];
        size_t digit_count = 0;

        if (is_pointer) {
            digit_count = 16;
            for (size_t index = 0; index < 16; index++) {
                digits[15u - index] = alphabet[value & 0xFu];
                value >>= 4;
            }
        } else {
            unsigned int base = is_hex ? 16u : 10u;
            do {
                digits[digit_count++] = alphabet[value % base];
                value /= base;
            } while (value != 0);

            for (size_t index = 0; index < digit_count / 2u; index++) {
                char temporary = digits[index];
                digits[index] = digits[digit_count - 1u - index];
                digits[digit_count - 1u - index] = temporary;
            }
        }

        const char *prefix = "";
        size_t prefix_length = 0;
        if (negative) {
            prefix = "-";
            prefix_length = 1;
        } else if (is_pointer) {
            prefix = "0x";
            prefix_length = 2;
        }

        int effective_width = width;
        if (is_pointer && effective_width < 18) {
            effective_width = 18;
        }
        int content_length = (int)prefix_length + (int)digit_count;
        int padding = effective_width > content_length ? effective_width - content_length : 0;

        if (left_aligned) {
            emit_string(prefix, (int)prefix_length, &written);
            emit_string(digits, (int)digit_count, &written);
            emit_repeat(' ', padding, &written);
        } else if (zero_padded) {
            emit_string(prefix, (int)prefix_length, &written);
            emit_repeat('0', padding, &written);
            emit_string(digits, (int)digit_count, &written);
        } else {
            emit_repeat(' ', padding, &written);
            emit_string(prefix, (int)prefix_length, &written);
            emit_string(digits, (int)digit_count, &written);
        }
    }

    return written;
}

int console_printf(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    int written = console_vprintf(format, arguments);
    va_end(arguments);
    return written;
}

/* ------------------------------------------------------------------------- */
/* High-level input helpers (thin wrappers around the input layer)           */
/* ------------------------------------------------------------------------- */

bool console_read_line(char *buffer, size_t capacity) {
    return input_read_line(buffer, capacity);
}

char console_read_char(void) {
    return input_getchar();
}

bool console_has_input(void) {
    return input_has_char();
}

bool console_try_read_char(char *character) {
    return input_try_read_char(character);
}

bool console_try_read_event(struct input_event *event) {
    return input_try_read_event(event);
}
