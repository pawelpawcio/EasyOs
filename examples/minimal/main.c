/*
 * EasyOs minimal example kernel.
 *
 * After the one-call easyos_init() the console and keyboard libraries behave
 * like a tiny stdio: console_write_line(), console_printf(), console_read_line()
 * and console_has_input()/console_try_read_char() are all you need.
 *
 * No IDT, PIC or interrupt setup is required: the PS/2 keyboard is polled on
 * demand. Limine's framebuffer request, request markers and the C entry point
 * (_start) all come from the library, so this file is the entire kernel.
 */
#include <easyos/easyos.h>

void kmain(void) {
    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];

    easyos_init(fb);                        // console + keyboard in one call

    console_clear();
    console_write_line("Hello from easyOs!");

    char name[64];
    console_write("Your name: ");
    console_read_line(name, sizeof(name));  // echo + Backspace + Ctrl+U/C
    console_printf("Hello, %s!\n", name);

    if (console_has_input()) {              // non-blocking check: did the user type?
        char c;
        console_try_read_char(&c);
    }
}
