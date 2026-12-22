/*
 * easyOs example - interactive shell demo built on top of the easyOs
 * console, input and keyboard libraries.
 *
 * This file is NOT part of the library. The minimal example kernel is
 * examples/minimal/main.c; build.bat compiles this demo into build\shell.iso.
 * Unlike the minimal kernel, the demo also enables the optional PS/2 IRQ1
 * path to show hardware interrupts working next to the polling fallback.
 */
#include <limine.h>

#include <easyos/easyos.h>
#include "interrupts.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Limine requests ----------------------------------------------------- */

/*
 * The base revision, request markers and framebuffer_request come from the
 * library (include/easyos/easyos.h + lib/easyos/limine.c). Only the extra
 * bootloader-info request specific to this demo is defined here.
 */
__attribute__((used, section(".limine_requests")))
static volatile struct limine_bootloader_info_request bootloader_info_request = {
    .id = LIMINE_BOOTLOADER_INFO_REQUEST_ID,
    .revision = 0
};

/* ---- Shell ----------------------------------------------------------------- */

static const struct limine_framebuffer *g_framebuffer;
static const char *g_bootloader_name = "Limine";
static const char *g_bootloader_version = "unknown";
static bool g_fs_ready;

static char ascii_lower(char character) {
    if (character >= 'A' && character <= 'Z') {
        return (char)(character - 'A' + 'a');
    }
    return character;
}

/* Case-insensitive match of the first word on the line. */
static bool command_is(const char *line, const char *name) {
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    while (*name != '\0') {
        if (ascii_lower(*line) != ascii_lower(*name)) {
            return false;
        }
        line++;
        name++;
    }
    return *line == '\0' || *line == ' ' || *line == '\t';
}

/* Text after the first word, with leading spaces skipped. */
static const char *command_argument(const char *line) {
    while (*line != '\0' && *line != ' ' && *line != '\t') {
        line++;
    }
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    return line;
}

static void print_help(void) {
    console_set_colors(CONSOLE_COLOR_CYAN, CONSOLE_DEFAULT_BACKGROUND);
    console_write_line("Available commands");
    console_reset_colors();
    console_write_line("  help            show this help");
    console_write_line("  clear, cls      clear the framebuffer console");
    console_write_line("  echo <text>     print <text> back");
    console_write_line("  info            framebuffer, console and keyboard information");
    console_write_line("  keys            keyboard driver counters (IRQs, scancodes, queues)");
    console_write_line("  events          drain and print raw key events (arrows, F-keys, ...)");
    console_write_line("  colors          print the console colour palette");
    console_write_line("  disk            ATA disks and mounted FAT filesystem information");
    console_write_line("  format [label]  format the first ATA disk (MBR + boot + data) and mount the data partition");
    console_write_line("  install         write EasyOs boot files + Limine BIOS boot code to the disk");
    console_write_line("  setup [label]   format the first ATA disk, then install EasyOs on it");
    console_write_line("  ls [path]       list a FAT directory (default: root)");
    console_write_line("  cat <file>      print a file from the FAT disk");
    console_write_line("  tasks           show ideas for what to implement next");
    console_write_line("  halt            stop the CPU (close the emulator window to exit)");
    console_putc('\n');
    console_write_line("Prompt editing: Backspace, Ctrl+U (clear line), Ctrl+C (cancel line).");
}

static void print_info(void) {
    console_printf("Bootloader : %s %s\n", g_bootloader_name, g_bootloader_version);
    console_printf("Framebuffer: %llux%llux%u, pitch %llu bytes\n",
                   (unsigned long long)g_framebuffer->width,
                   (unsigned long long)g_framebuffer->height,
                   (unsigned)g_framebuffer->bpp,
                   (unsigned long long)g_framebuffer->pitch);
    console_printf("Console    : %zu x %zu cells, %zu x %zu px per cell\n",
                   console_columns(), console_rows(),
                   console_cell_width(), console_cell_height());

    size_t row = 0;
    size_t column = 0;
    console_get_cursor(&row, &column);
    console_printf("Cursor     : row %zu, column %zu\n", row, column);

    console_printf("Keyboard   : %s\n", keyboard_is_ready() ? "PS/2 ready (IRQ1 + polling fallback)" : "not detected");
    console_printf("  IRQ1 count   : %llu\n", (unsigned long long)keyboard_irq_count());
    console_printf("  scancodes    : %llu\n", (unsigned long long)keyboard_scancode_count());
    console_printf("  queued input : %zu raw events, %zu chars\n", input_pending_events(), input_pending_chars());

    if (g_fs_ready) {
        struct block_device *disk = fs_device();
        console_printf("Filesystem : %s on %s, %llu KiB total, %llu KiB free%s\n",
                       fs_type(), disk != NULL ? disk->name : "?",
                       (unsigned long long)(fs_total_bytes() / 1024u),
                       (unsigned long long)(fs_free_bytes() / 1024u),
                       fs_is_read_only() ? ", read-only" : "");
    } else {
        console_write_line("Filesystem : not mounted (attach a disk with run.bat shell disk)");
    }
}

static void print_keys(void) {
    console_printf("PS/2 keyboard: %s\n", keyboard_is_ready() ? "ready" : "not detected");
    console_printf("IRQ1 interrupts : %llu\n", (unsigned long long)keyboard_irq_count());
    console_printf("scancodes read  : %llu\n", (unsigned long long)keyboard_scancode_count());
    console_printf("raw events      : %zu pending\n", input_pending_events());
    console_printf("cooked chars    : %zu pending\n", input_pending_chars());
    console_write_line("Raw events expose arrows, F-keys and modifiers via input.h.");
    console_write_line("The shell reads chars only; use 'events' to inspect raw events.");
}

static void print_events(void) {
    struct input_event event;
    size_t count = 0;

    console_write_line("Draining raw key events (newest last):");
    while (input_try_read_event(&event)) {
        console_printf("  %-9s ch=0x%02x mods=0x%02x\n",
                       key_name(event.key),
                       (unsigned)(unsigned char)event.ch,
                       (unsigned)event.modifiers);
        count++;
        if (count >= 24u) {
            console_write_line("  ... (queue has more events)");
            break;
        }
    }
    console_printf("  %zu event(s) shown; raw events now pending: %zu\n",
                   count, input_pending_events());
}

static void print_color_sample(const char *name, uint32_t color) {
    console_set_colors(color, CONSOLE_DEFAULT_BACKGROUND);
    console_write(name);
    console_reset_colors();
}

static void print_colors(void) {
    console_write_line("Console palette (use console_set_colors(fg, bg)):");
    console_putc(' ');
    print_color_sample("black", CONSOLE_COLOR_BLACK);
    print_color_sample("red", CONSOLE_COLOR_RED);
    print_color_sample("green", CONSOLE_COLOR_GREEN);
    print_color_sample("yellow", CONSOLE_COLOR_YELLOW);
    print_color_sample("blue", CONSOLE_COLOR_BLUE);
    print_color_sample("magenta", CONSOLE_COLOR_MAGENTA);
    print_color_sample("cyan", CONSOLE_COLOR_CYAN);
    print_color_sample("white", CONSOLE_COLOR_WHITE);
    console_putc('\n');
    console_write("Current: fg=0x");
    console_printf("%06x", (unsigned)console_get_foreground());
    console_write(" bg=0x");
    console_printf("%06x", (unsigned)console_get_background());
    console_putc('\n');
}

static void print_disk(void) {
    int disks = ata_disk_count();
    console_printf("ATA disks (primary IDE bus): %d\n", disks);
    for (int i = 0; i < disks; i++) {
        struct block_device *device = ata_disk(i);
        if (device == NULL) {
            continue;
        }
        const char *model = ata_model(i);
        console_printf("  %s: %s%s%llu KiB (%llu sectors of 512 bytes), %s\n",
                       device->name,
                       model[0] != '\0' ? model : "unknown model",
                       model[0] != '\0' ? ", " : "",
                       (unsigned long long)(block_size_bytes(device) / 1024u),
                       (unsigned long long)device->sector_count,
                       block_is_read_only(device) ? "read-only" : "read/write");
    }

    if (fs_is_mounted()) {
        struct block_device *device = fs_device();
        console_printf("Mounted: %s on %s%s\n", fs_type(),
                       device != NULL ? device->name : "?",
                       fs_is_read_only() ? " (read-only)" : " (read/write)");
        console_printf("  total : %llu KiB\n",
                       (unsigned long long)(fs_total_bytes() / 1024u));
        console_printf("  free  : %llu KiB\n",
                       (unsigned long long)(fs_free_bytes() / 1024u));
        console_write_line("The FAT driver reads 8.3 and VFAT long names and can create files.");
    } else {
        console_write_line("No FAT filesystem mounted.");
        console_write_line("Attach a disk image with: run.bat shell disk");
    }
    console_write_line("Commands: format [label], install, setup [label], ls [path], cat <file>");
}

static bool format_first_disk(const char *label) {
    if (ata_disk_count() <= 0) {
        console_write_line("No ATA disk found. Attach one with: run.bat shell disk");
        return false;
    }
    struct block_device *disk = ata_disk(0);
    console_printf("Formatting %s (%llu KiB): boot (16 MiB) + data partitions...\n",
                   disk->name,
                   (unsigned long long)(block_size_bytes(disk) / 1024u));
    if (!fs_format(disk, label)) {
        g_fs_ready = fs_is_mounted();
        console_write_line("Format failed (disk is read-only, too small, or a write did not complete).");
        return false;
    }
    g_fs_ready = fs_is_mounted();
    struct block_device *mounted = fs_device();
    console_printf("Formatted: %s on %s, %llu KiB total, %llu KiB free.\n",
                   fs_type(), mounted != NULL ? mounted->name : "?",
                   (unsigned long long)(fs_total_bytes() / 1024u),
                   (unsigned long long)(fs_free_bytes() / 1024u));
    return true;
}

static void install_first_disk(void) {
    if (ata_disk_count() <= 0) {
        console_write_line("No ATA disk found. Attach one with: run.bat shell disk");
        return;
    }
    struct block_device *disk = ata_disk(0);
    console_write_line("Installing EasyOs boot files and Limine BIOS boot code...");
    if (!easyos_install(disk)) {
        g_fs_ready = fs_is_mounted();
        console_printf("Install failed: %s\n", easyos_install_error());
        return;
    }
    g_fs_ready = fs_is_mounted();
    console_printf("Installed EasyOs on %s. Boot it from disk with: run.bat bootdisk\n",
                   disk->name);
}

static void setup_first_disk(const char *label) {
    if (format_first_disk(label)) {
        install_first_disk();
    }
}

static void print_ls(const char *path) {
    if (!g_fs_ready) {
        console_write_line("No filesystem mounted. Attach a disk with: run.bat shell disk");
        return;
    }
    if (path == NULL || *path == '\0') {
        path = "/";
    }

    struct fs_entry entries[24];
    int total = fs_list(path, entries, 24);
    if (total < 0) {
        console_printf("Not a directory or not found: '%s'\n", path);
        return;
    }

    console_printf("Directory %s (%d entr%s)\n", path, total,
                   total == 1 ? "y" : "ies");
    int shown = total < 24 ? total : 24;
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

static void print_cat(const char *path) {
    if (!g_fs_ready) {
        console_write_line("No filesystem mounted. Attach a disk with: run.bat shell disk");
        return;
    }
    if (path == NULL || *path == '\0') {
        console_write_line("Usage: cat <file>");
        return;
    }

    static char buffer[4096];
    size_t size = 0;
    if (!fs_read_file(path, buffer, sizeof(buffer) - 1, &size)) {
        if (size > sizeof(buffer) - 1) {
            console_printf("%s is too large (%zu bytes, limit %zu)\n",
                           path, size, sizeof(buffer) - 1);
        } else {
            console_printf("Cannot read '%s'.\n", path);
        }
        return;
    }

    buffer[size] = '\0';
    console_write(buffer);
    if (size == 0 || buffer[size - 1] != '\n') {
        console_putc('\n');
    }
}

static void print_tasks(void) {
    console_write_line("Suggested next steps:");
    console_write_line("  [x] FAT16 format + file/directory writes from inside the kernel");
    console_write_line("  [x] install EasyOs boot files on the disk (BIOS + UEFI layout)");
    console_write_line("  [ ] boot the installed disk under OVMF (UEFI) as well as BIOS");
    console_write_line("  [ ] rename, delete and subdirectory removal in the FAT driver");
    console_write_line("  [ ] USB HID / xHCI keyboard driver");
    console_write_line("  [ ] migrate keyboard IRQ to IOAPIC + base revision 6");
    console_write_line("  [ ] PIT/APIC timer, sleep and ticks");
    console_write_line("  [ ] Polish keyboard layout + UTF-8/CP852 glyphs");
    console_write_line("  [ ] ANSI escape sequences and a full-screen editor");
}

static void execute_command(const char *line) {
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    if (*line == '\0') {
        return;
    }

    if (command_is(line, "help") || command_is(line, "?")) {
        print_help();
    } else if (command_is(line, "clear") || command_is(line, "cls")) {
        console_clear();
    } else if (command_is(line, "echo")) {
        console_write_line(command_argument(line));
    } else if (command_is(line, "info") || command_is(line, "about")) {
        print_info();
    } else if (command_is(line, "keys") || command_is(line, "kbd") || command_is(line, "status")) {
        print_keys();
    } else if (command_is(line, "events") || command_is(line, "event")) {
        print_events();
    } else if (command_is(line, "colors") || command_is(line, "colours")) {
        print_colors();
    } else if (command_is(line, "disk") || command_is(line, "disks") || command_is(line, "mount")) {
        print_disk();
    } else if (command_is(line, "format") || command_is(line, "fmt")) {
        (void)format_first_disk(command_argument(line));
    } else if (command_is(line, "install")) {
        install_first_disk();
    } else if (command_is(line, "setup")) {
        setup_first_disk(command_argument(line));
    } else if (command_is(line, "ls") || command_is(line, "dir")) {
        print_ls(command_argument(line));
    } else if (command_is(line, "cat") || command_is(line, "type")) {
        print_cat(command_argument(line));
    } else if (command_is(line, "tasks") || command_is(line, "todo")) {
        print_tasks();
    } else if (command_is(line, "halt")) {
        console_set_colors(CONSOLE_COLOR_YELLOW, CONSOLE_DEFAULT_BACKGROUND);
        console_write_line("CPU halted. Close the emulator window to exit.");
        console_reset_colors();
        for (;;) {
            interrupts_disable();
            cpu_halt();
        }
    } else {
        console_set_colors(CONSOLE_COLOR_RED, CONSOLE_DEFAULT_BACKGROUND);
        console_printf("Unknown command: '%s'\n", line);
        console_reset_colors();
        console_write_line("Type 'help' to see the list of commands.");
    }
}

static void print_banner(void) {
    console_set_colors(CONSOLE_COLOR_CYAN, CONSOLE_DEFAULT_BACKGROUND);
    console_write_line("  easyOs 0.1.0  |  Limine + framebuffer console + PS/2 keyboard");
    console_reset_colors();
    console_write_line("  ------------------------------------------------------------");
    console_printf("  Bootloader : %s %s\n", g_bootloader_name, g_bootloader_version);
    console_printf("  Framebuffer: %llux%llux%u @ %p (pitch %llu)\n",
                   (unsigned long long)g_framebuffer->width,
                   (unsigned long long)g_framebuffer->height,
                   (unsigned)g_framebuffer->bpp,
                   g_framebuffer->address,
                   (unsigned long long)g_framebuffer->pitch);
    console_printf("  Console    : %zu x %zu cells, %zu x %zu px per cell\n",
                   console_columns(), console_rows(),
                   console_cell_width(), console_cell_height());
    console_printf("  Keyboard   : PS/2 %s\n", keyboard_is_ready() ? "ready (IRQ1 + polling fallback, US layout)" : "NOT DETECTED");
    if (g_fs_ready) {
        struct block_device *disk = fs_device();
        console_printf("  Filesystem : %s on %s (%llu KiB free%s)\n",
                       fs_type(), disk != NULL ? disk->name : "?",
                       (unsigned long long)(fs_free_bytes() / 1024u),
                       fs_is_read_only() ? ", read-only" : "");
    } else {
        console_write_line("  Filesystem : not mounted (use 'run.bat shell disk' for a disk)");
    }
    console_write_line("  Disk tools : format [label], install, setup [label] (then run.bat bootdisk)");
    console_write_line("  Type 'help' to list commands.");
    console_putc('\n');
}

static void shell_run(const struct limine_framebuffer *framebuffer,
                      const struct limine_bootloader_info_response *bootloader) {
    g_framebuffer = framebuffer;

    if (bootloader != NULL) {
        if (bootloader->name != NULL) {
            g_bootloader_name = bootloader->name;
        }
        if (bootloader->version != NULL) {
            g_bootloader_version = bootloader->version;
        }
    }

    print_banner();

    char line[128];
    for (;;) {
        console_set_colors(CONSOLE_COLOR_GREEN, CONSOLE_DEFAULT_BACKGROUND);
        console_write("easyOs> ");
        console_reset_colors();

        if (console_read_line(line, sizeof(line))) {
            execute_command(line);
        }
    }
}

__attribute__((noreturn))
static void halt_forever(void) {
    for (;;) {
        interrupts_disable();
        cpu_halt();
    }
}

void kmain(void) {
    struct limine_framebuffer_response *response = framebuffer_request.response;
    if (response == NULL || response->framebuffer_count < 1
     || response->framebuffers == NULL || response->framebuffers[0] == NULL) {
        halt_forever();
    }

    struct limine_framebuffer *framebuffer = response->framebuffers[0];
    if (!easyos_init(framebuffer)) {
        halt_forever();
    }

    /* Optional: IDT + 8259 PIC so the PS/2 keyboard also raises IRQ1. */
    interrupts_init();
    interrupts_enable();

    /* Probe the ATA bus and mount the first FAT filesystem (if a disk exists). */
    g_fs_ready = fs_init();

    shell_run(framebuffer, bootloader_info_request.response);
    halt_forever();
}
