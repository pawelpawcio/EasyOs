/* easyOs - tiny x86-64 helpers shared by the kernel and the libraries. */
#ifndef EASYOS_CPU_H
#define EASYOS_CPU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Save RFLAGS and disable maskable interrupts. Use with irq_restore(). */
static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile("pushfq\n\tpopq %0\n\tcli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    __asm__ volatile("pushq %0\n\tpopfq" :: "r"(flags) : "memory", "cc");
}

static inline void irq_enable(void) {
    __asm__ volatile("sti" ::: "memory");
}

static inline void irq_disable(void) {
    __asm__ volatile("cli" ::: "memory");
}

static inline void cpu_pause(void) {
    __asm__ volatile("pause" ::: "memory");
}

static inline void cpu_halt(void) {
    __asm__ volatile("hlt" ::: "memory");
}

static inline void outb(uint16_t port, uint8_t value) {
    __asm__ volatile("outb %0, %1" :: "a"(value), "Nd"(port) : "memory");
}

static inline uint8_t inb(uint16_t port) {
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

static inline void outw(uint16_t port, uint16_t value) {
    __asm__ volatile("outw %0, %1" :: "a"(value), "Nd"(port) : "memory");
}

static inline uint16_t inw(uint16_t port) {
    uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");
    return value;
}

/* A short delay for slow legacy I/O devices such as the 8259 PIC. */
static inline void io_wait(void) {
    outb(0x80, 0);
}

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_CPU_H */
