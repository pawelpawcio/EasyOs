/*
 * EasyOs filesystem example.
 *
 * Boots from the CD image and mounts the first ATA disk that carries a FAT
 * filesystem. build.bat generates build\disk.img with tools/mkdisk.c; start it
 * with:
 *
 *   run.bat files
 *
 * The program is plain C: easyos_init(), fs_init(), fs_list(), fs_stat(),
 * fs_read_file() and the console helpers. No assembly, no IDT, no heap.
 */
#include <easyos/easyos.h>

static void print_directory(const char *path) {
    struct fs_entry entries[16];
    int total = fs_list(path, entries, 16);
    if (total < 0) {
        console_printf("Cannot open directory '%s'.\n", path);
        return;
    }

    console_printf("%s: %d entr%s\n", path, total, total == 1 ? "y" : "ies");

    int shown = total < 16 ? total : 16;
    for (int i = 0; i < shown; i++) {
        if (entries[i].is_dir) {
            console_printf("  %-12s <DIR>\n", entries[i].name);
        } else {
            console_printf("  %-12s %8u bytes\n",
                           entries[i].name, (unsigned)entries[i].size);
        }
    }
    if (total > shown) {
        console_printf("  ... and %d more\n", total - shown);
    }
}

void kmain(void) {
    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
    if (!easyos_init(fb)) {
        return;
    }

    console_clear();
    console_set_colors(CONSOLE_COLOR_CYAN, CONSOLE_DEFAULT_BACKGROUND);
    console_write_line("EasyOs filesystem example");
    console_reset_colors();
    console_write_line("--------------------------");
    console_putc('\n');

    if (!fs_init()) {
        console_write_line("No FAT filesystem found on the ATA disks.");
        console_write_line("Start QEMU with the demo disk attached:");
        console_write_line("  run.bat files");
        return;
    }

    struct block_device *disk = fs_device();
    console_printf("Mounted %s on %s\n", fs_type(), disk != NULL ? disk->name : "?");
    console_printf("  size : %llu KiB\n",
                   (unsigned long long)(fs_total_bytes() / 1024u));
    console_printf("  free : %llu KiB (%s)\n",
                   (unsigned long long)(fs_free_bytes() / 1024u),
                   fs_is_read_only() ? "read-only" : "read/write");
    console_putc('\n');

    print_directory("/");
    console_putc('\n');
    print_directory("DOCS");
    console_putc('\n');

    static char buffer[2048];
    size_t size = 0;
    if (fs_read_file("HELLO.TXT", buffer, sizeof(buffer) - 1, &size)) {
        buffer[size] = '\0';
        console_write_line("HELLO.TXT:");
        console_write(buffer);
        if (size == 0 || buffer[size - 1] != '\n') {
            console_putc('\n');
        }
    } else if (size > sizeof(buffer) - 1) {
        console_printf("HELLO.TXT is too large for the example buffer (%zu bytes).\n",
                       size);
    } else {
        console_write_line("HELLO.TXT was not found.");
    }

    console_putc('\n');
    console_write_line("That is all - the CPU halts after kmain() returns.");
}
