/*
 * easyOs - PS/2 keyboard driver (8042 controller, translated scancode set 1).
 */
#ifndef EASYOS_KEYBOARD_H
#define EASYOS_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Initialise the i8042 controller and enable keyboard scanning.
 * The driver uses IRQ1 (vector 0x21) when interrupts are enabled and can also
 * be polled with keyboard_poll() when interrupts are disabled or missed.
 * Returns true if the keyboard acknowledged the enable-scancode command.
 */
bool keyboard_init(void);

/* True if keyboard_init() succeeded. */
bool keyboard_is_ready(void);

/* Drain all bytes currently waiting in the i8042 output buffer. IRQ-safe. */
void keyboard_poll(void);

/* Called from the IRQ1 interrupt stub. Sends key events into the input layer. */
void keyboard_irq_handler(void);

/* Diagnostic counters. */
uint64_t keyboard_irq_count(void);
uint64_t keyboard_scancode_count(void);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_KEYBOARD_H */
