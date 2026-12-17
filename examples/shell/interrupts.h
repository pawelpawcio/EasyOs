/* EasyOs shell example - x86-64 IDT, exceptions and legacy 8259 PIC. */
#ifndef EXAMPLE_INTERRUPTS_H
#define EXAMPLE_INTERRUPTS_H

#include <stdint.h>

/* Load our IDT, remap the PIC to vectors 0x20..0x2F and mask all IRQs. */
void interrupts_init(void);

/* Unmask the legacy keyboard IRQ (IRQ1) and enable interrupts (STI). */
void interrupts_enable(void);

/* Disable maskable interrupts (CLI). */
void interrupts_disable(void);

/* Low-level IRQ line control for future drivers (PIT, serial, ...). */
void interrupts_enable_irq(uint8_t irq);
void interrupts_disable_irq(uint8_t irq);

#endif /* EXAMPLE_INTERRUPTS_H */
