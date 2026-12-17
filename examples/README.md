# EasyOs examples

Both examples link against the same `libeasyos.a` library and use the
library's shared linker script (`lib/easyos/linker.ld`), Limine requests and
C entry point (`_start` in `lib/easyos/limine.c`). The only file you write
for a minimal kernel is `examples/minimal/main.c`.

| Folder | ISO | Description |
|--------|-----|-------------|
| `minimal/` | `easyos.iso` | A single C file: `easyos_init()`, `console_write_line()`, `console_read_line()`, `console_printf()`, plus a non-blocking input check. No IDT, PIC, IRQ setup or assembly file; the PS/2 keyboard is polled. |
| `shell/` | `build/shell.iso` | Interactive demo built on the same library: `help`, `echo`, `info`, `keys`, `events`, `colors`, `clear`, `halt`. Adds its own IDT, 8259 PIC and IRQ1 handler to show hardware interrupts next to polling. |

## minimal/

`main.c` is the whole kernel program. The library provides the Limine
framebuffer request, base revision, request markers, the C `_start` entry
point (aligns the stack, calls `kmain()`, halts the CPU on return) and the
linker script. There is nothing else to write in C or assembly.

Run it with:

```
build.bat
qemu-system-x86_64 -M pc -m 512M -cdrom easyos.iso -boot d -vga std
```

or simply `run.bat`.

## shell/

`shell.c` uses `console_read_line()` for input and adds raw key-event
inspection. It links with `interrupts.c`, `isr.S` and `interrupts.h`, which
install an IDT, remap the legacy 8259 PIC and unmask IRQ1.

Run it with:

```
run.bat shell
```

| Command | Action |
|---------|--------|
| `help`, `?` | list commands |
| `clear`, `cls` | clear the console |
| `echo <text>` | print text back |
| `info`, `about` | framebuffer, console, cursor and keyboard information |
| `keys`, `kbd`, `status` | IRQ1, scancode and input-queue counters |
| `events`, `event` | drain and print raw key events (arrows, F1-F12, modifiers) |
| `colors`, `colours` | print the console colour palette |
| `tasks`, `todo` | print suggested next steps |
| `halt` | stop the CPU (`cli; hlt`) |

Line editing: Backspace, Ctrl+U (clear line), Ctrl+C (cancel line).
