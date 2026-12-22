# EasyOs examples

All examples link against the same `libeasyos.a` library and use the
library's shared linker script (`lib/easyos/linker.ld`), Limine requests and
C entry point (`_start` in `lib/easyos/limine.c`). The only file you write
for a minimal kernel is `examples/minimal/main.c`.

| Folder | ISO | Description |
|--------|-----|-------------|
| `minimal/` | `easyos.iso` | A single C file: `easyos_init()`, `console_write_line()`, `console_read_line()`, `console_printf()`, plus a non-blocking input check. No IDT, PIC, IRQ setup or assembly file; the PS/2 keyboard is polled. |
| `files/` | `build/files.iso` | Filesystem demo in a single C file: mounts the FAT disk, lists `/` and `DOCS`, and reads `HELLO.TXT`. Start with the demo disk (`run.bat files`). |
| `shell/` | `build/shell.iso` | Interactive demo built on the same library: `help`, `echo`, `info`, `keys`, `events`, `colors`, `disk`, `format`, `install`, `setup`, `ls`, `cat`, `clear`, `halt`. Adds its own IDT, 8259 PIC and IRQ1 handler to show hardware interrupts next to polling. |

`build.bat` also builds `build/mkdisk.exe` (host tool from `tools/mkdisk.c`)
and uses it to create the 16 MiB FAT16 demo image `build/disk.img` with
`HELLO.TXT`, `README.TXT`, `DOCS/` (`INFO.TXT`, `LICENSE.TXT`,
`SUB/DEEP.TXT`) and an empty `EMPTY/` folder. To pack your own folder:

```
build\mkdisk.exe build\disk.img C:\path\to\folder [size-mb]
```

Names are converted to uppercase 8.3 (longer names are truncated and get a
`~1`, `~2`, ... suffix), hidden files are skipped, and `size-mb` is 9..127
(default 16). The kernel driver also reads VFAT long names and can create
them when writing files.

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

## files/

`main.c` is another single-file kernel. It calls `easyos_init(fb)` and then
`fs_init()`, which probes the primary IDE bus and mounts the FAT filesystem
of the first disk it finds (the data partition on a two-partition disk).
It prints the filesystem type, total size and free
space, lists `/` and `DOCS` with `fs_list()`, and reads `HELLO.TXT` with
`fs_read_file()`. Without a disk it prints a hint to use `run.bat files`.
Only the library's FAT, block and ATA code is used; no extra assembly or
interrupt setup is needed.

Run it with:

```
run.bat files
```

or manually:

```
qemu-system-x86_64 -M pc -m 512M -cdrom build\files.iso -boot d -vga std ^
  -drive file=build\disk.img,format=raw,if=ide,index=0,media=disk
```

## shell/

`shell.c` uses `console_read_line()` for input and adds raw key-event
inspection. It links with `interrupts.c`, `isr.S` and `interrupts.h`, which
install an IDT, remap the legacy 8259 PIC and unmask IRQ1. At startup it
calls `fs_init()`; when a disk is attached the `disk`, `ls` and `cat`
commands work on the mounted FAT filesystem, and `format` / `install` /
`setup` format the disk and install EasyOs on it.

Run it with:

```
run.bat shell        :: no disk
run.bat shell disk   :: with build\disk.img attached
```

To install EasyOs on the disk, type `setup` (or `format` then `install`) in
the shell at the `easyos>` prompt, close QEMU, then boot the installed disk
with no ISO attached:

```
run.bat bootdisk
```

`run.bat bootdisk` does not rebuild, so the installed `build\disk.img` stays
intact. The installed disk boots in BIOS and UEFI QEMU and `install` can be
run again from the installed system.

| Command | Action |
|---------|--------|
| `help`, `?` | list commands |
| `clear`, `cls` | clear the console |
| `echo <text>` | print text back |
| `info`, `about` | framebuffer, console, cursor, keyboard and filesystem information |
| `keys`, `kbd`, `status` | IRQ1, scancode and input-queue counters |
| `events`, `event` | drain and print raw key events (arrows, F1-F12, modifiers) |
| `colors`, `colours` | print the console colour palette |
| `disk`, `disks`, `mount` | ATA disks and mounted FAT filesystem information |
| `format [label]`, `fmt` | format the first ATA disk (MBR + boot + data partitions) and mount the data partition |
| `install` | write EasyOs boot files and Limine BIOS boot code to the first ATA disk |
| `setup [label]` | format the first ATA disk and install EasyOs on it |
| `ls [path]`, `dir` | list a FAT directory (default: root) |
| `cat <file>`, `type` | print a file from the FAT disk (up to 4 KiB) |
| `tasks`, `todo` | print suggested next steps |
| `halt` | stop the CPU (`cli; hlt`) |

Line editing: Backspace, Ctrl+U (clear line), Ctrl+C (cancel line).
