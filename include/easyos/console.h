/*
 * easyOs - framebuffer text console built on top of the Limine framebuffer.
 *
 * Quick start:
 *     struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
 *     console_init(fb);
 *     console_clear();
 *     console_write_line("Hello from easyOs!");
 *     char name[64];
 *     console_write("Your name: ");
 *     console_read_line(name, sizeof(name));
 *     console_printf("Hello, %s! (%zux%zu cells)\n", name, console_columns(), console_rows());
 *
 * The console is a fixed cell grid (ASCII 32..126, 8x8 bitmap font scaled up
 * automatically), with scrolling, a software cursor, colours and printf().
 */
#ifndef EASYOS_CONSOLE_H
#define EASYOS_CONSOLE_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limine.h>

#include <easyos/input.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 0xRRGGBB colours accepted by console_set_colors(). */
#define CONSOLE_RGB(r, g, b) \
    ((((uint32_t)(r) & 0xFFu) << 16) | (((uint32_t)(g) & 0xFFu) << 8) | ((uint32_t)(b) & 0xFFu))

#define CONSOLE_COLOR_BLACK   0x000000u
#define CONSOLE_COLOR_RED     0xF87171u
#define CONSOLE_COLOR_GREEN   0x4ADE80u
#define CONSOLE_COLOR_YELLOW  0xFACC15u
#define CONSOLE_COLOR_BLUE    0x60A5FAu
#define CONSOLE_COLOR_MAGENTA 0xC084FCu
#define CONSOLE_COLOR_CYAN    0x22D3EEu
#define CONSOLE_COLOR_WHITE   0xE5E7EBu
#define CONSOLE_COLOR_GRAY    0x94A3B8u

/* Default dark theme used by console_init() / console_reset_colors(). */
#define CONSOLE_DEFAULT_FOREGROUND 0xE5E7EBu
#define CONSOLE_DEFAULT_BACKGROUND 0x0B1220u

/*
 * Initialise the console from a Limine framebuffer.
 * Supports RGB framebuffers with 16, 24 or 32 bits per pixel.
 * Returns false if the framebuffer is missing or unsupported.
 */
bool console_init(const struct limine_framebuffer *framebuffer);

/* True after a successful console_init(). All drawing functions are no-ops before that. */
bool console_is_ready(void);

/* Fill the whole screen with the current background colour and home the cursor. */
void console_clear(void);

/* Output one character. Handles '\n', '\r', '\t', '\b' and '\f' (clear). */
void console_putc(char character);

/* Output a NUL-terminated string without adding a newline. NULL is ignored. */
void console_write(const char *text);

/* Output a NUL-terminated string followed by '\n'. NULL prints only the newline. */
void console_write_line(const char *text);

/* Convenience wrappers. */
void console_newline(void);
void console_backspace(void);

/*
 * Formatted output, streamed directly into the console.
 * Supported: %% %c %s %d %i %u %x %X %p, flags '-' and '0', decimal width,
 * and length modifiers l, ll, z (h is accepted and ignored).
 * Returns the number of characters passed to console_putc().
 */
int console_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
int console_vprintf(const char *format, va_list arguments);

/* Set the colours used for all following output. Colours are 0xRRGGBB values. */
void console_set_colors(uint32_t foreground, uint32_t background);

/* Restore CONSOLE_DEFAULT_FOREGROUND / CONSOLE_DEFAULT_BACKGROUND. */
void console_reset_colors(void);

uint32_t console_get_foreground(void);
uint32_t console_get_background(void);

/* Move the software cursor (clamped to the console grid). */
void console_set_cursor(size_t row, size_t column);
void console_get_cursor(size_t *row, size_t *column);

/* Show or hide the underline cursor. */
void console_set_cursor_visible(bool visible);

/* Console grid geometry in characters. */
size_t console_columns(void);
size_t console_rows(void);

/* Pixel size of a single character cell. */
size_t console_cell_width(void);
size_t console_cell_height(void);

/*
 * High-level input helpers, so simple programs only need console.h.
 * The keyboard is initialised automatically on first use, and polling works
 * even when interrupts/IDT are not set up (call easyos_init() for one-call
 * setup, or console_init() alone is enough for these functions).
 */

/* Blocking line editor: echoes into the console, returns true on Enter. */
bool console_read_line(char *buffer, size_t capacity);

/* Blocking: wait for and return the next cooked character. */
char console_read_char(void);

/* Non-blocking: was a character typed? try_read returns false if the queue is empty. */
bool console_has_input(void);
bool console_try_read_char(char *character);

/* Non-blocking raw key events (arrows, F-keys, modifiers); see input.h. */
bool console_try_read_event(struct input_event *event);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_CONSOLE_H */
