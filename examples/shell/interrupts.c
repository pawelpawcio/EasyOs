/*
 * EasyOs shell example - IDT setup, exception reporting and 8259 PIC handling.
 */
#include "interrupts.h"

#include <easyos/console.h>
#include <easyos/cpu.h>
#include <easyos/keyboard.h>
#include <easyos/string.h>

#define PIC1_COMMAND 0x20
#define PIC1_DATA    0x21
#define PIC2_COMMAND 0xA0
#define PIC2_DATA    0xA1

#define PIC_EOI 0x20

#define IRQ_VECTOR_BASE 32u
#define IRQ_LINE_COUNT  16u
#define ISR_STUB_COUNT  (32u + IRQ_LINE_COUNT)

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attributes;
    uint16_t offset_middle;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

struct idt_pointer {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/* Matches the stack layout built by isr.S. */
struct interrupt_frame {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rbp;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rbx;
    uint64_t rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

extern const uintptr_t isr_stub_table[ISR_STUB_COUNT];

static struct idt_entry g_idt[256];
static struct idt_pointer g_idt_pointer;

static const char *const g_exception_names[32] = {
    "Divide Error (#DE)",
    "Debug (#DB)",
    "Non-Maskable Interrupt",
    "Breakpoint (#BP)",
    "Overflow (#OF)",
    "Bound Range Exceeded (#BR)",
    "Invalid Opcode (#UD)",
    "Device Not Available (#NM)",
    "Double Fault (#DF)",
    "Coprocessor Segment Overrun",
    "Invalid TSS (#TS)",
    "Segment Not Present (#NP)",
    "Stack-Segment Fault (#SS)",
    "General Protection Fault (#GP)",
    "Page Fault (#PF)",
    "Reserved (15)",
    "x87 Floating-Point (#MF)",
    "Alignment Check (#AC)",
    "Machine Check (#MC)",
    "SIMD Floating-Point (#XM)",
    "Virtualization (#VE)",
    "Control Protection (#CP)",
    "Reserved (22)",
    "Reserved (23)",
    "Reserved (24)",
    "Reserved (25)",
    "Reserved (26)",
    "Reserved (27)",
    "Hypervisor Injection (#HV)",
    "VMM Communication (#VC)",
    "Security Exception (#SX)",
    "Reserved (31)"
};

static void idt_set_gate(size_t vector, uintptr_t handler, uint8_t attributes, uint16_t selector) {
    g_idt[vector].offset_low = (uint16_t)(handler & 0xFFFFu);
    g_idt[vector].selector = selector;
    g_idt[vector].ist = 0;
    g_idt[vector].type_attributes = attributes;
    g_idt[vector].offset_middle = (uint16_t)((handler >> 16) & 0xFFFFu);
    g_idt[vector].offset_high = (uint32_t)((handler >> 32) & 0xFFFFFFFFu);
    g_idt[vector].reserved = 0;
}

static void pic_remap_and_mask(void) {
    /* ICW1: start initialisation in cascade mode. */
    outb(PIC1_COMMAND, 0x11); io_wait();
    outb(PIC2_COMMAND, 0x11); io_wait();

    /* ICW2: vector offsets - master 0x20, slave 0x28. */
    outb(PIC1_DATA, 0x20); io_wait();
    outb(PIC2_DATA, 0x28); io_wait();

    /* ICW3: slave is connected to IRQ2 of the master. */
    outb(PIC1_DATA, 0x04); io_wait();
    outb(PIC2_DATA, 0x02); io_wait();

    /* ICW4: 8086 mode, normal EOI. */
    outb(PIC1_DATA, 0x01); io_wait();
    outb(PIC2_DATA, 0x01); io_wait();

    /* Start with every IRQ line masked. */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void interrupts_init(void) {
    uint16_t code_segment;
    __asm__ volatile("mov %%cs, %0" : "=r"(code_segment));

    memset(g_idt, 0, sizeof(g_idt));
    for (size_t vector = 0; vector < ISR_STUB_COUNT; vector++) {
        /* 0x8E: present, DPL 0, 64-bit interrupt gate. */
        idt_set_gate(vector, isr_stub_table[vector], 0x8E, code_segment);
    }

    g_idt_pointer.limit = (uint16_t)(sizeof(g_idt) - 1u);
    g_idt_pointer.base = (uint64_t)(uintptr_t)&g_idt[0];
    __asm__ volatile("lidt %0" :: "m"(g_idt_pointer) : "memory");

    pic_remap_and_mask();
}

void interrupts_enable_irq(uint8_t irq) {
    if (irq < 8) {
        outb(PIC1_DATA, (uint8_t)(inb(PIC1_DATA) & ~(1u << irq)));
    } else if (irq < 16) {
        outb(PIC2_DATA, (uint8_t)(inb(PIC2_DATA) & ~(1u << (irq - 8u))));
        outb(PIC1_DATA, (uint8_t)(inb(PIC1_DATA) & ~(1u << 2)));
    }
}

void interrupts_disable_irq(uint8_t irq) {
    if (irq < 8) {
        outb(PIC1_DATA, (uint8_t)(inb(PIC1_DATA) | (1u << irq)));
    } else if (irq < 16) {
        outb(PIC2_DATA, (uint8_t)(inb(PIC2_DATA) | (1u << (irq - 8u))));
    }
}

void interrupts_enable(void) {
    interrupts_enable_irq(1); /* legacy keyboard IRQ */
    irq_enable();
}

void interrupts_disable(void) {
    irq_disable();
}

static uint8_t pic_read_isr(uint16_t command_port) {
    outb(command_port, 0x0B); /* OCW3: read In-Service Register */
    return inb(command_port);
}

static void irq_dispatch(uint8_t irq) {
    /* Ignore spurious IRQ7/IRQ15 so they never corrupt the EOI sequence. */
    if (irq == 7) {
        if ((pic_read_isr(PIC1_COMMAND) & 0x80u) == 0) {
            return;
        }
    } else if (irq == 15) {
        if ((pic_read_isr(PIC2_COMMAND) & 0x80u) == 0) {
            outb(PIC1_COMMAND, PIC_EOI); /* spurious slave IRQ still needs master EOI */
            return;
        }
    }

    if (irq == 1) {
        keyboard_irq_handler();
    }

    if (irq >= 8) {
        outb(PIC2_COMMAND, PIC_EOI);
    }
    outb(PIC1_COMMAND, PIC_EOI);
}

__attribute__((noreturn))
static void exception_panic(const struct interrupt_frame *frame) {
    uint64_t vector = frame->vector;
    const char *name = (vector < 32) ? g_exception_names[vector] : "Unknown exception";

    irq_disable();
    console_set_colors(CONSOLE_COLOR_RED, CONSOLE_DEFAULT_BACKGROUND);
    console_printf("\nKERNEL PANIC: CPU exception %llu - %s\n",
                   (unsigned long long)vector, name);
    console_printf("  error code : 0x%llx\n", (unsigned long long)frame->error_code);
    console_printf("  rip        : 0x%llx\n", (unsigned long long)frame->rip);
    console_printf("  cs         : 0x%llx\n", (unsigned long long)frame->cs);
    console_printf("  rflags     : 0x%llx\n", (unsigned long long)frame->rflags);
    console_printf("  rsp        : 0x%llx\n", (unsigned long long)frame->rsp);
    console_reset_colors();

    for (;;) {
        irq_disable();
        cpu_halt();
    }
}

void isr_dispatch(struct interrupt_frame *frame) {
    if (frame->vector < 32) {
        exception_panic(frame);
    }
    if (frame->vector >= IRQ_VECTOR_BASE && frame->vector < IRQ_VECTOR_BASE + IRQ_LINE_COUNT) {
        irq_dispatch((uint8_t)(frame->vector - IRQ_VECTOR_BASE));
    }
}
