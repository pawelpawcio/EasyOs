/*
 * easyOs - keyboard input layer.
 *
 * The keyboard driver pushes events here. Two views of the same input stream
 * are available:
 *   - raw key events (input_has_event / input_try_read_event / input_wait_event)
 *   - cooked characters (input_has_char / input_try_read_char / input_getchar)
 * and a ready-made line editor (input_read_line) which echoes into the console.
 *
 * For simple "did the user type something?" polling use:
 *     char c;
 *     if (input_has_char()) { ... }         // or if (input_try_read_char(&c))
 *         console_printf("key: %c\n", c);
 *
 * Pick either the raw event queue or the character queue for consumption in a
 * given loop; pushing into one queue never removes data from the other.
 */
#ifndef EASYOS_INPUT_H
#define EASYOS_INPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KEY_NONE = 0,
    KEY_CHAR,        /* printable character, see event.ch */
    KEY_ENTER,
    KEY_BACKSPACE,
    KEY_TAB,
    KEY_ESCAPE,
    KEY_DELETE,
    KEY_INSERT,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_F1,
    KEY_F2,
    KEY_F3,
    KEY_F4,
    KEY_F5,
    KEY_F6,
    KEY_F7,
    KEY_F8,
    KEY_F9,
    KEY_F10,
    KEY_F11,
    KEY_F12,
    KEY_UNKNOWN
} key_code_t;

#define INPUT_MOD_SHIFT      (1u << 0)
#define INPUT_MOD_CTRL       (1u << 1)
#define INPUT_MOD_ALT        (1u << 2)
#define INPUT_MOD_CAPS_LOCK  (1u << 3)

struct input_event {
    key_code_t key;       /* logical key */
    char ch;              /* character for the cooked stream, 0 if none */
    uint8_t modifiers;    /* INPUT_MOD_* bit mask at the time of the press */
    uint8_t reserved;
};

/*
 * Reset the input queues and initialise the keyboard driver.
 * Call interrupts_init() before this and interrupts_enable() after it.
 */
void input_init(void);

/* Poll the keyboard hardware for pending bytes. Called automatically by all readers. */
void input_poll(void);

/*
 * Inject an event from a keyboard driver. IRQ-safe. Put the printable/control
 * character in event.ch to also make it available through the cooked stream.
 * Additional keyboard drivers (for example USB HID) can call this directly.
 */
void input_push_event(const struct input_event *event);

/* Raw key event queue. */
size_t input_pending_events(void);
bool input_has_event(void);
bool input_try_read_event(struct input_event *event);
struct input_event input_wait_event(void);

/* Cooked character stream (printable ASCII plus '\n', '\b', '\t', ESC, Ctrl codes). */
size_t input_pending_chars(void);
bool input_has_char(void);
bool input_try_read_char(char *character);
char input_getchar(void);

/*
 * Blocking line editor: echoes typed characters into the console and returns
 * true when Enter is pressed (the result is NUL-terminated, without '\n').
 * Backspace and Ctrl+U edit the line; Ctrl+C cancels and returns false.
 * The console must be initialised for echoing (otherwise the line is silent).
 * Returns false immediately if buffer is NULL or capacity is 0.
 */
bool input_read_line(char *buffer, size_t capacity);

/* Human-readable key name, mainly useful for debug output. */
const char *key_name(key_code_t key);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_INPUT_H */
