/*
 * easyOs - Limine boot protocol requests provided by the library.
 *
 * The linker script keeps .limine_requests* even with --gc-sections, and the
 * archive member containing this file is pulled in as soon as a program uses
 * easyos_init() or the framebuffer_request symbol. A kernel therefore only
 * needs:
 *
 *     #include <easyos/easyos.h>
 *     void kmain(void) { ... }
 */
#include <easyos/easyos.h>

#include <stdbool.h>
#include <stdint.h>

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(4);

__attribute__((used, section(".limine_requests")))
volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
volatile struct limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

/* Internal check used by easyos_init(); also keeps this object linked in. */
bool easyos_boot_protocol_supported(void) {
    return LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision);
}

/*
 * C entry point called by Limine (see lib/easyos/linker.ld: ENTRY(_start)).
 * It lets a kernel be just "void kmain(void) { ... }":
 *   - aligns the stack to the x86-64 SysV ABI,
 *   - calls kmain(),
 *   - halts the CPU if kmain() returns.
 * The symbol is weak so an advanced kernel can still provide its own _start.
 */
extern void kmain(void);

__attribute__((noreturn, weak))
void _start(void) {
    __asm__ volatile("andq $-16, %%rsp" ::: "memory");
    kmain();
    for (;;) {
        __asm__ volatile("cli; hlt" ::: "memory");
    }
}
