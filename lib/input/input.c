/*
 * easyOs - input layer: raw key events, cooked characters and a line editor.
 */
#include <easyos/console.h>
#include <easyos/cpu.h>
#include <easyos/input.h>
#include <easyos/keyboard.h>
#include <easyos/string.h>

#define INPUT_EVENT_QUEUE_SIZE 64u
#define INPUT_CHAR_QUEUE_SIZE  128u

static struct input_event g_event_queue[INPUT_EVENT_QUEUE_SIZE];
static size_t g_event_head;
static size_t g_event_tail;
static size_t g_event_count;

static char g_char_queue[INPUT_CHAR_QUEUE_SIZE];
static size_t g_char_head;
static size_t g_char_tail;
static size_t g_char_count;

static bool g_input_initialized;

void input_init(void) {
    /*
     * Keep interrupts off while the queues and the controller are reset, so
     * an early IRQ1 cannot race with initialisation.
     */
    uint64_t flags = irq_save();

    g_event_head = 0;
    g_event_tail = 0;
    g_event_count = 0;
    g_char_head = 0;
    g_char_tail = 0;
    g_char_count = 0;

    (void)keyboard_init();

    g_input_initialized = true;
    irq_restore(flags);
}

void input_poll(void) {
    /*
     * Convenience for tiny programs: using any input/console reader without
     * calling input_init() first initialises the keyboard on demand. Polling
     * the 8042 works even when interrupts and the IDT are not set up.
     */
    if (!g_input_initialized) {
        input_init();
    }
    keyboard_poll();
}

void input_push_event(const struct input_event *event) {
    if (event == NULL) {
        return;
    }

    uint64_t flags = irq_save();

    /*
     * Keep the most recent events when the raw queue is full. The shell only
     * consumes cooked characters, so this queue can fill up during normal use;
     * dropping the oldest event keeps recent arrows/modifiers available.
     */
    if (g_event_count == INPUT_EVENT_QUEUE_SIZE) {
        g_event_head = (g_event_head + 1u) % INPUT_EVENT_QUEUE_SIZE;
        g_event_count--;
    }
    g_event_queue[g_event_tail] = *event;
    g_event_tail = (g_event_tail + 1u) % INPUT_EVENT_QUEUE_SIZE;
    g_event_count++;

    if (event->ch != '\0' && g_char_count < INPUT_CHAR_QUEUE_SIZE) {
        g_char_queue[g_char_tail] = event->ch;
        g_char_tail = (g_char_tail + 1u) % INPUT_CHAR_QUEUE_SIZE;
        g_char_count++;
    }

    irq_restore(flags);
}

size_t input_pending_events(void) {
    input_poll();
    uint64_t flags = irq_save();
    size_t count = g_event_count;
    irq_restore(flags);
    return count;
}

bool input_has_event(void) {
    return input_pending_events() != 0;
}

bool input_try_read_event(struct input_event *event) {
    input_poll();
    if (event == NULL) {
        return false;
    }

    uint64_t flags = irq_save();
    if (g_event_count == 0) {
        irq_restore(flags);
        return false;
    }

    *event = g_event_queue[g_event_head];
    g_event_head = (g_event_head + 1u) % INPUT_EVENT_QUEUE_SIZE;
    g_event_count--;
    irq_restore(flags);
    return true;
}

struct input_event input_wait_event(void) {
    struct input_event event;
    for (;;) {
        input_poll();
        if (input_try_read_event(&event)) {
            return event;
        }
        cpu_pause();
    }
}

size_t input_pending_chars(void) {
    input_poll();
    uint64_t flags = irq_save();
    size_t count = g_char_count;
    irq_restore(flags);
    return count;
}

bool input_has_char(void) {
    return input_pending_chars() != 0;
}

bool input_try_read_char(char *character) {
    input_poll();
    if (character == NULL) {
        return false;
    }

    uint64_t flags = irq_save();
    if (g_char_count == 0) {
        irq_restore(flags);
        return false;
    }

    *character = g_char_queue[g_char_head];
    g_char_head = (g_char_head + 1u) % INPUT_CHAR_QUEUE_SIZE;
    g_char_count--;
    irq_restore(flags);
    return true;
}

char input_getchar(void) {
    char character;
    for (;;) {
        input_poll();
        if (input_try_read_char(&character)) {
            return character;
        }
        cpu_pause();
    }
}

bool input_read_line(char *buffer, size_t capacity) {
    if (buffer == NULL || capacity == 0) {
        return false;
    }

    size_t length = 0;
    buffer[0] = '\0';

    for (;;) {
        char character = input_getchar();

        if (character == '\r') {
            character = '\n';
        }

        if (character == '\n') {
            buffer[length] = '\0';
            console_putc('\n');
            return true;
        }

        if (character == '\b' || character == 0x7F) {
            if (length > 0) {
                length--;
                buffer[length] = '\0';
                console_putc('\b');
            }
            continue;
        }

        if (character == 0x15) { /* Ctrl+U: erase the whole line */
            while (length > 0) {
                length--;
                console_putc('\b');
            }
            buffer[0] = '\0';
            continue;
        }

        if (character == 0x03) { /* Ctrl+C: cancel input */
            console_write("^C");
            console_putc('\n');
            buffer[0] = '\0';
            return false;
        }

        if ((unsigned char)character >= 0x20u && character != 0x7F) {
            if (length + 1u < capacity) {
                buffer[length++] = character;
                buffer[length] = '\0';
                console_putc(character);
            }
        }
    }
}

const char *key_name(key_code_t key) {
    switch (key) {
        case KEY_NONE: return "NONE";
        case KEY_CHAR: return "CHAR";
        case KEY_ENTER: return "ENTER";
        case KEY_BACKSPACE: return "BACKSPACE";
        case KEY_TAB: return "TAB";
        case KEY_ESCAPE: return "ESCAPE";
        case KEY_DELETE: return "DELETE";
        case KEY_INSERT: return "INSERT";
        case KEY_UP: return "UP";
        case KEY_DOWN: return "DOWN";
        case KEY_LEFT: return "LEFT";
        case KEY_RIGHT: return "RIGHT";
        case KEY_HOME: return "HOME";
        case KEY_END: return "END";
        case KEY_PAGE_UP: return "PAGE_UP";
        case KEY_PAGE_DOWN: return "PAGE_DOWN";
        case KEY_F1: return "F1";
        case KEY_F2: return "F2";
        case KEY_F3: return "F3";
        case KEY_F4: return "F4";
        case KEY_F5: return "F5";
        case KEY_F6: return "F6";
        case KEY_F7: return "F7";
        case KEY_F8: return "F8";
        case KEY_F9: return "F9";
        case KEY_F10: return "F10";
        case KEY_F11: return "F11";
        case KEY_F12: return "F12";
        case KEY_UNKNOWN:
        default:
            return "UNKNOWN";
    }
}
