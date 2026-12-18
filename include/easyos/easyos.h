/* easyOs - umbrella header for the easyOs freestanding libraries. */
#ifndef EASYOS_EASYOS_H
#define EASYOS_EASYOS_H

#include <stdbool.h>
#include <limine.h>

#include <easyos/ata.h>
#include <easyos/block.h>
#include <easyos/console.h>
#include <easyos/cpu.h>
#include <easyos/fs.h>
#include <easyos/input.h>
#include <easyos/install.h>
#include <easyos/keyboard.h>
#include <easyos/string.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Limine framebuffer request, defined by the library (lib/easyos/limine.c).
 * Together with the base-revision and request markers it is placed in the
 * .limine_requests section, so a normal kernel does not need to repeat any
 * Limine boilerplate: #include <easyos/easyos.h> is enough.
 */
extern volatile struct limine_framebuffer_request framebuffer_request;

/*
 * Limine module request, also defined by the library (lib/easyos/limine.c).
 * The module_path lines in limine.conf pass the kernel ELF, Limine files and
 * boot blob to easyos_install().
 */
extern volatile struct limine_module_request module_request;

/*
 * One-call setup for simple programs: initialise the framebuffer console and
 * the PS/2 keyboard/input layer. Returns false if the framebuffer cannot be
 * used. Keyboard input initially works by polling, so no IDT/PIC setup or
 * interrupt enable is required; call console_write_line(), console_read_line()
 * etc. right after this function and everything just works.
 *
 * If you also want hardware IRQ1 (optional, more efficient), set up your
 * interrupts and enable them afterwards, as examples/shell/shell.c does.
 */
bool easyos_init(const struct limine_framebuffer *framebuffer);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_EASYOS_H */
