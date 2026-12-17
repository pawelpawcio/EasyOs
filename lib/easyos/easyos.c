/* easyOs - one-call library setup for small programs. */
#include <easyos/easyos.h>

/* Defined in limine.c: checks LIMINE_BASE_REVISION_SUPPORTED(). */
bool easyos_boot_protocol_supported(void);

bool easyos_init(const struct limine_framebuffer *framebuffer) {
    if (!easyos_boot_protocol_supported()) {
        return false;
    }
    if (!console_init(framebuffer)) {
        return false;
    }
    input_init();
    return true;
}
