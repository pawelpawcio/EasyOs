/*
 * easyOs - PS/2 keyboard driver for the 8042 controller.
 *
 * The controller is configured for IRQ1 and scancode translation (set 2 ->
 * set 1), which is the standard setup used by PC firmware. Key presses are
 * decoded into input events with a US-QWERTY layout, Shift/Ctrl/Alt and
 * Caps Lock support, and E0-prefixed navigation keys.
 */
#include <easyos/cpu.h>
#include <easyos/input.h>
#include <easyos/keyboard.h>

#define PS2_DATA_PORT    0x60
#define PS2_STATUS_PORT  0x64
#define PS2_COMMAND_PORT 0x64

#define PS2_STATUS_OBF 0x01 /* output buffer full */
#define PS2_STATUS_IBF 0x02 /* input buffer full */
#define PS2_STATUS_AUX 0x20 /* data came from the auxiliary (mouse) port */

#define PS2_CMD_READ_CONFIG  0x20
#define PS2_CMD_WRITE_CONFIG 0x60
#define PS2_CMD_DISABLE_PORT1 0xAD
#define PS2_CMD_ENABLE_PORT1  0xAE

#define PS2_DEV_ENABLE_SCANNING 0xF4
#define PS2_DEV_ACK             0xFA
#define PS2_DEV_RESEND          0xFE

#define PS2_TIMEOUT 1000000u

static bool g_ready;
static bool g_extended;
static unsigned int g_pause_skip;

static bool g_shift_left;
static bool g_shift_right;
static bool g_ctrl_left;
static bool g_ctrl_right;
static bool g_alt_left;
static bool g_alt_right;
static bool g_caps_lock;

static volatile uint64_t g_irq_count;
static volatile uint64_t g_scancode_count;

/*
 * Unshifted US-QWERTY map for scancode set 1. Control keys and letters that
 * need special handling are mostly filtered before this table is consulted.
 */
static const char g_map_normal[128] = {
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',
    [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0',
    [0x0C] = '-', [0x0D] = '=',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
    [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l',
    [0x27] = ';', [0x28] = '\'', [0x29] = '`', [0x2B] = '\\',
    [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b',
    [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/',
    [0x37] = '*', [0x39] = ' ',
    /* Numeric keypad (non-extended codes). */
    [0x47] = '7', [0x48] = '8', [0x49] = '9', [0x4A] = '-',
    [0x4B] = '4', [0x4C] = '5', [0x4D] = '6', [0x4E] = '+',
    [0x4F] = '1', [0x50] = '2', [0x51] = '3', [0x52] = '0', [0x53] = '.'
};

/* Characters produced while Shift is held. */
static const char g_map_shift[128] = {
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
    [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+',
    [0x1A] = '{', [0x1B] = '}',
    [0x27] = ':', [0x28] = '"', [0x29] = '~', [0x2B] = '|',
    [0x33] = '<', [0x34] = '>', [0x35] = '?',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', [0x48] = '8', [0x49] = '9', [0x4A] = '-',
    [0x4B] = '4', [0x4C] = '5', [0x4D] = '6', [0x4E] = '+',
    [0x4F] = '1', [0x50] = '2', [0x51] = '3', [0x52] = '0', [0x53] = '.'
};

static bool wait_input_empty(void) {
    for (uint32_t attempt = 0; attempt < PS2_TIMEOUT; attempt++) {
        if ((inb(PS2_STATUS_PORT) & PS2_STATUS_IBF) == 0) {
            return true;
        }
        cpu_pause();
    }
    return false;
}

static bool wait_output_full(void) {
    for (uint32_t attempt = 0; attempt < PS2_TIMEOUT; attempt++) {
        if ((inb(PS2_STATUS_PORT) & PS2_STATUS_OBF) != 0) {
            return true;
        }
        cpu_pause();
    }
    return false;
}

static bool controller_command(uint8_t command) {
    if (!wait_input_empty()) {
        return false;
    }
    outb(PS2_COMMAND_PORT, command);
    return true;
}

static bool controller_write(uint8_t value) {
    if (!wait_input_empty()) {
        return false;
    }
    outb(PS2_DATA_PORT, value);
    return true;
}

static bool controller_read(uint8_t *value) {
    if (!wait_output_full()) {
        return false;
    }
    *value = inb(PS2_DATA_PORT);
    return true;
}

static void flush_output(void) {
    for (unsigned int i = 0; i < 64 && (inb(PS2_STATUS_PORT) & PS2_STATUS_OBF) != 0; i++) {
        (void)inb(PS2_DATA_PORT);
    }
}

static uint8_t current_modifiers(void) {
    uint8_t modifiers = 0;
    if (g_shift_left || g_shift_right) {
        modifiers |= INPUT_MOD_SHIFT;
    }
    if (g_ctrl_left || g_ctrl_right) {
        modifiers |= INPUT_MOD_CTRL;
    }
    if (g_alt_left || g_alt_right) {
        modifiers |= INPUT_MOD_ALT;
    }
    if (g_caps_lock) {
        modifiers |= INPUT_MOD_CAPS_LOCK;
    }
    return modifiers;
}

static void emit_event(key_code_t key, char character, uint8_t modifiers) {
    struct input_event event;
    event.key = key;
    event.ch = character;
    event.modifiers = modifiers;
    event.reserved = 0;
    input_push_event(&event);
}

static key_code_t normal_special_key(uint8_t code) {
    switch (code) {
        case 0x01: return KEY_ESCAPE;
        case 0x0E: return KEY_BACKSPACE;
        case 0x0F: return KEY_TAB;
        case 0x1C: return KEY_ENTER;
        case 0x3B: return KEY_F1;
        case 0x3C: return KEY_F2;
        case 0x3D: return KEY_F3;
        case 0x3E: return KEY_F4;
        case 0x3F: return KEY_F5;
        case 0x40: return KEY_F6;
        case 0x41: return KEY_F7;
        case 0x42: return KEY_F8;
        case 0x43: return KEY_F9;
        case 0x44: return KEY_F10;
        case 0x57: return KEY_F11;
        case 0x58: return KEY_F12;
        default: return KEY_NONE;
    }
}

static char character_for_special_key(key_code_t key) {
    switch (key) {
        case KEY_ENTER: return '\n';
        case KEY_BACKSPACE: return '\b';
        case KEY_TAB: return '\t';
        case KEY_ESCAPE: return 0x1B;
        default: return '\0';
    }
}

static void handle_extended_make(uint8_t code, uint8_t modifiers) {
    key_code_t key;
    char character = '\0';

    switch (code) {
        case 0x1C: key = KEY_ENTER; character = '\n'; break;
        case 0x35: key = KEY_CHAR; character = '/'; break;
        case 0x47: key = KEY_HOME; break;
        case 0x48: key = KEY_UP; break;
        case 0x49: key = KEY_PAGE_UP; break;
        case 0x4B: key = KEY_LEFT; break;
        case 0x4D: key = KEY_RIGHT; break;
        case 0x4F: key = KEY_END; break;
        case 0x50: key = KEY_DOWN; break;
        case 0x51: key = KEY_PAGE_DOWN; break;
        case 0x52: key = KEY_INSERT; break;
        case 0x53: key = KEY_DELETE; break;
        default: return; /* unknown extended key: ignore */
    }

    emit_event(key, character, modifiers);
}

static void handle_normal_make(uint8_t code, uint8_t modifiers) {
    key_code_t special = normal_special_key(code);
    if (special != KEY_NONE) {
        emit_event(special, character_for_special_key(special), modifiers);
        return;
    }

    char character = g_map_normal[code];
    if (character == '\0') {
        return;
    }

    if (character >= 'a' && character <= 'z') {
        bool shift = (modifiers & INPUT_MOD_SHIFT) != 0;
        bool caps = (modifiers & INPUT_MOD_CAPS_LOCK) != 0;
        if (shift != caps) {
            character = (char)(character - 'a' + 'A');
        }
    } else if ((modifiers & INPUT_MOD_SHIFT) != 0) {
        char shifted = g_map_shift[code];
        if (shifted != '\0') {
            character = shifted;
        }
    }

    if ((modifiers & INPUT_MOD_CTRL) != 0) {
        if (character >= 'a' && character <= 'z') {
            character = (char)(character - 'a' + 1);
        } else if (character >= 'A' && character <= 'Z') {
            character = (char)(character - 'A' + 1);
        } else if (character == '[') {
            character = 0x1B;
        } else if (character == '\\') {
            character = 0x1C;
        } else if (character == ']') {
            character = 0x1D;
        } else if (character == '^') {
            character = 0x1E;
        } else if (character == '_') {
            character = 0x1F;
        }
    }

    emit_event(KEY_CHAR, character, modifiers);
}

static void process_scancode(uint8_t code, bool extended, bool release) {
    uint8_t modifiers = current_modifiers();

    if (extended) {
        /* Right Ctrl and Right Alt are modifiers too. */
        if (code == 0x1D) {
            g_ctrl_right = !release;
            return;
        }
        if (code == 0x38) {
            g_alt_right = !release;
            return;
        }
        if (!release) {
            handle_extended_make(code, modifiers);
        }
        return;
    }

    switch (code) {
        case 0x2A: g_shift_left = !release; return;
        case 0x36: g_shift_right = !release; return;
        case 0x1D: g_ctrl_left = !release; return;
        case 0x38: g_alt_left = !release; return;
        case 0x3A:
            if (!release) {
                g_caps_lock = !g_caps_lock;
            }
            return;
        default:
            break;
    }

    if (!release) {
        handle_normal_make(code, modifiers);
    }
}

static void decode_byte(uint8_t byte) {
    if (byte == 0xE0) {
        g_extended = true;
        return;
    }

    if (byte == 0xE1) {
        /* Pause produces a long E1-prefixed sequence; ignore it completely. */
        g_extended = false;
        g_pause_skip = 5;
        return;
    }

    if (g_pause_skip > 0) {
        g_pause_skip--;
        return;
    }

    /*
     * Do not filter ACK/BAT bytes here: keyboard_init() drains them before
     * interrupts are enabled. In scancode set 1, 0xAA is the release code of
     * the left Shift key (and 0xFA/0xEE/0xFE also look like key releases),
     * so treating them as device responses would leave modifiers stuck.
     */
    bool extended = g_extended;
    g_extended = false;

    bool release = (byte & 0x80u) != 0;
    uint8_t code = (uint8_t)(byte & 0x7Fu);
    process_scancode(code, extended, release);
}

bool keyboard_init(void) {
    uint64_t flags = irq_save();
    bool success = false;

    g_ready = false;
    g_extended = false;
    g_pause_skip = 0;
    g_shift_left = false;
    g_shift_right = false;
    g_ctrl_left = false;
    g_ctrl_right = false;
    g_alt_left = false;
    g_alt_right = false;
    g_caps_lock = false;
    g_irq_count = 0;
    g_scancode_count = 0;

    flush_output();

    /* Temporarily disable the first PS/2 port while reconfiguring it. */
    if (!controller_command(PS2_CMD_DISABLE_PORT1)) {
        goto done;
    }

    uint8_t config = 0;
    if (!controller_command(PS2_CMD_READ_CONFIG) || !controller_read(&config)) {
        goto done;
    }

    config |= 0x01;   /* enable IRQ1 for the keyboard */
    config &= (uint8_t)~0x10; /* enable the keyboard clock */
    config |= 0x40;   /* translate scancode set 2 to set 1 */

    if (!controller_command(PS2_CMD_WRITE_CONFIG) || !controller_write(config)) {
        goto done;
    }
    if (!controller_command(PS2_CMD_ENABLE_PORT1)) {
        goto done;
    }

    flush_output();

    /* Send "enable scanning" and wait for ACK (retry on RESEND). */
    bool acknowledged = false;
    for (unsigned int attempt = 0; attempt < 3 && !acknowledged; attempt++) {
        if (!controller_write(PS2_DEV_ENABLE_SCANNING)) {
            break;
        }
        for (unsigned int read_attempt = 0; read_attempt < 8; read_attempt++) {
            if (!wait_output_full()) {
                break;
            }
            uint8_t response = inb(PS2_DATA_PORT);
            if (response == PS2_DEV_ACK) {
                acknowledged = true;
                break;
            }
            if (response == PS2_DEV_RESEND) {
                break;
            }
            /* Ignore unrelated bytes such as BAT_OK or echo and keep reading. */
        }
    }

    if (!acknowledged) {
        goto done;
    }

    flush_output();
    g_ready = true;
    success = true;

done:
    irq_restore(flags);
    return success;
}

bool keyboard_is_ready(void) {
    return g_ready;
}

void keyboard_poll(void) {
    uint64_t flags = irq_save();

    if (g_ready) {
        for (unsigned int i = 0; i < 64; i++) {
            uint8_t status = inb(PS2_STATUS_PORT);
            if ((status & PS2_STATUS_OBF) == 0) {
                break;
            }
            uint8_t byte = inb(PS2_DATA_PORT);
            if ((status & PS2_STATUS_AUX) != 0) {
                continue; /* mouse data: not ours */
            }
            g_scancode_count++;
            decode_byte(byte);
        }
    }

    irq_restore(flags);
}

void keyboard_irq_handler(void) {
    g_irq_count++;
    keyboard_poll();
}

uint64_t keyboard_irq_count(void) {
    return g_irq_count;
}

uint64_t keyboard_scancode_count(void) {
    return g_scancode_count;
}
