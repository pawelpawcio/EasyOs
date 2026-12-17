# EasyOs

**EasyOs is a small freestanding C library for x86-64 hobby operating systems
booted with [Limine](https://limine-bootloader.org/).** It gives you a ready
framebuffer text console, a PS/2 keyboard driver with both polling and
interrupt support, a line editor, and a compact input layer, so a minimal
kernel can be written in just a few lines of C.

EasyOs is a library and starter kit, not a complete operating system: it does
not impose a scheduler, memory manager or file system. You keep full control
of your kernel and link only the helpers you need.

```c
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

    if (console_has_input()) {              // non-blocking check
        char c;
        console_try_read_char(&c);
    }
}
```

That is the complete `examples/minimal/main.c`. No IDT, PIC or interrupt
setup is needed for it to work.

## Features

- **Framebuffer console** - 8x8 bitmap font scaled automatically to the
  framebuffer, 16/24/32 bpp RGB support, scrolling, software cursor,
  24-bit RGB colours and a built-in `console_printf()`.
- **Line editing** - `console_read_line()` / `input_read_line()` with echo,
  Backspace, Ctrl+U (clear line) and Ctrl+C (cancel line).
- **Non-blocking input** - check for and read characters or raw key events
  without waiting (`console_has_input()`, `console_try_read_char()`,
  `console_try_read_event()`, `input_has_event()`, ...).
- **PS/2 keyboard driver** - i8042 controller, translated scancode set 1,
  Shift/Ctrl/Alt/Caps Lock, extended keys (arrows, F1-F12, Home/End, ...),
  US QWERTY layout. Works by polling out of the box and also provides an IRQ1
  handler for kernels that set up an IDT and PIC.
- **One-call setup** - `easyos_init(fb)` initialises the console and input
  layer. The library also supplies the Limine framebuffer request, base
  revision tag and request markers, so your kernel needs no Limine
  boilerplate.
- **No heap, no libc** - all buffers are static or supplied by Limine, and
  the library builds with `-nostdlib`.
- **Example build scripts** - `build.bat` builds `libeasyos.a` and two
  bootable hybrid BIOS + UEFI ISO images with Clang/LLD and `xorriso`.

## Repository layout

```
.
├─ include/easyos/          Public headers
│  ├─ easyos.h              Umbrella header + easyos_init()
│  ├─ console.h             Framebuffer console + high-level input helpers
│  ├─ input.h               Input queues, events and line editor
│  ├─ keyboard.h            PS/2 keyboard driver
│  ├─ string.h              Freestanding string/memory routines
│  └─ cpu.h                 Inline port I/O and interrupt helpers
├─ lib/
│  ├─ console/console.c     Console implementation + mini printf
│  ├─ console/font8x8.h     8x8 bitmap font (public domain)
│  ├─ input/input.c         Raw event queue, cooked char queue, line editor
│  ├─ keyboard/ps2.c        i8042 / PS/2 keyboard driver
│  ├─ string/string.c       memset, memcpy, strlen, ...
│  ├─ easyos/easyos.c       easyos_init()
│  ├─ easyos/limine.c       Limine requests, markers and the C _start entry point
│  └─ easyos/linker.ld      Shared Limine ELF linker script (VMA 0xffffffff80000000)
├─ examples/
│  ├─ README.md             Notes about the examples
│  ├─ minimal/
│  │  └─ main.c             The entire minimal kernel (plain C only)
│  └─ shell/
│     ├─ shell.c            Optional interactive shell demo
│     ├─ interrupts.c       Example IDT, exceptions and 8259 PIC setup
│     ├─ interrupts.h
│     └─ isr.S              Interrupt stubs for the shell example
├─ third_party/README.md    Where to download Limine (files are not committed)
├─ limine.conf              Limine configuration copied to the ISO
├─ build.bat                Build libraries, examples and ISO images
├─ run.bat                  Build and launch QEMU
├─ LICENSE                  GPLv2
└─ README.md
```

## Requirements

The build scripts are `.bat` files for Windows (`cmd.exe`), so no `make`,
`nasm`, `gcc` or WSL is required.

| Tool | Purpose | Where the scripts look |
|------|---------|------------------------|
| Clang with `x86_64-unknown-none-elf` support | C and assembler compilation | `PATH`, then `%ProgramFiles%\LLVM\bin\clang.exe` |
| `ld.lld` | Linking kernels | `PATH`, then `%ProgramFiles%\LLVM\bin\ld.lld.exe` |
| `llvm-ar` | Creating `libeasyos.a` | `PATH`, then `%ProgramFiles%\LLVM\bin\llvm-ar.exe` |
| `xorriso` | Creating ISO images | `PATH`, then `%LOCALAPPDATA%\Cosmos\Tools\xorriso\xorriso.exe`, then `%ProgramFiles%\xorriso\xorriso.exe` |
| Limine binaries + `limine.h` | Bootloader and protocol header | `third_party\limine\` (downloaded separately, see below) |
| QEMU (`qemu-system-x86_64`) | Optional, for `run.bat` | `PATH`, then `%ProgramFiles%\qemu\qemu-system-x86_64.exe` |

## Getting Limine

EasyOs does **not** include Limine in this repository. Before the first build,
download the following files and place them in `third_party/limine/`. The
build was tested with **Limine v12.12.0**.

### 1. Limine bootloader binaries

Download `limine-binary.zip` from the Limine release page:

<https://github.com/limine-bootloader/limine/releases/download/v12.12.0/limine-binary.zip>

Extract the archive and copy these files into `third_party/limine/`:

| File in `limine-binary.zip` | Destination |
|-----------------------------|-------------|
| `limine-binary/BOOTX64.EFI` | `third_party/limine/BOOTX64.EFI` |
| `limine-binary/limine-bios.sys` | `third_party/limine/limine-bios.sys` |
| `limine-binary/limine-bios-cd.bin` | `third_party/limine/limine-bios-cd.bin` |
| `limine-binary/limine-uefi-cd.bin` | `third_party/limine/limine-uefi-cd.bin` |
| `limine-binary/limine-tool-windows-x86/limine.exe` | `third_party/limine/limine.exe` |

`BOOTX64.EFI`, `limine-bios.sys`, `limine-bios-cd.bin` and
`limine-uefi-cd.bin` are copied onto every ISO. `limine.exe` is the host
tool used by `build.bat` to install the Limine BIOS boot code
(`limine.exe bios-install`).

### 2. Limine protocol header

Download `limine.h` from the `limine-protocol` repository and save it as
`third_party/limine/limine.h`:

<https://raw.githubusercontent.com/limine-bootloader/limine-protocol/trunk/include/limine.h>

### Expected layout

After both steps, the directory should look like this:

```
third_party/
├─ README.md
└─ limine/                  (ignored by git, must be downloaded locally)
   ├─ BOOTX64.EFI
   ├─ limine.exe
   ├─ limine-bios.sys
   ├─ limine-bios-cd.bin
   ├─ limine-uefi-cd.bin
   └─ limine.h
```

`third_party/limine/` is listed in `.gitignore`, so git will not commit
Limine. Limine is distributed under the BSD-2-Clause license; the binary
release includes its own license and third-party notice files.

## Building

From the repository root in `cmd.exe`:

```
build.bat
```

The script performs a clean build:

1. Compiles the libraries in `lib/` and archives them into
   `build/libeasyos.a` (`string`, `console`, `input`, `keyboard`, `easyos`).
2. Compiles `examples/minimal/main.c`, links `build/easyos.elf` with the
   library's shared linker script `lib/easyos/linker.ld`.
3. Copies the Limine files and `limine.conf` into a staging directory,
   creates `easyos.iso` with `xorriso` and installs the BIOS boot code with
   `limine.exe bios-install`.
4. Compiles `examples/shell/` (the shell demo plus its example IDT/PIC code)
   and builds `build/shell.iso` the same way.

Outputs:

| Output | Description |
|--------|-------------|
| `build/libeasyos.a` | EasyOs static library |
| `build/easyos.elf` | Minimal example kernel (ELF64, VMA `0xffffffff80000000`) |
| `easyos.iso` | Hybrid BIOS + UEFI ISO of the minimal example |
| `build/shell.elf` | Shell example kernel |
| `build/shell.iso` | Hybrid BIOS + UEFI ISO of the shell example |

Other commands:

```
build.bat clean     remove build/, easyos.iso and iso_root/
build.bat help      show usage
```

## Running

The included `run.bat` rebuilds everything and starts QEMU with a PS/2
keyboard:

```
run.bat             :: minimal example (easyos.iso)
run.bat shell       :: shell example (build\shell.iso)
```

Manual BIOS boot:

```
qemu-system-x86_64 -M pc -m 512M -cdrom easyos.iso -boot d -vga std
```

Manual UEFI boot with OVMF (the NVRAM file must be writable, so use a copy
of `edk2-i386-vars.fd`):

```
qemu-system-x86_64 -M q35 -m 512M -cdrom easyos.iso -boot d -vga std ^
  -drive if=pflash,format=raw,readonly=on,file="%ProgramFiles%\qemu\share\edk2-x86_64-code.fd" ^
  -drive if=pflash,format=raw,file=edk2-x86_64-vars.fd
```

## Quick start: your first kernel

`examples/minimal/main.c` is the complete minimal kernel shown at the top of
this file:

```c
#include <easyos/easyos.h>

void kmain(void) {
    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];

    easyos_init(fb);

    console_clear();
    console_write_line("Hello from easyOs!");

    char name[64];
    console_write("Your name: ");
    console_read_line(name, sizeof(name));
    console_printf("Hello, %s!\n", name);

    if (console_has_input()) {
        char c;
        console_try_read_char(&c);
    }
}
```

How the pieces fit together:

- `#include <easyos/easyos.h>` pulls in all public headers and declares
  `framebuffer_request`.
- `lib/easyos/limine.c` defines `_start` (the C entry point called by Limine),
  `framebuffer_request`, the base revision tag (`LIMINE_BASE_REVISION(4)`) and
  the Limine request start/end markers in the `.limine_requests` section. You
  do not have to repeat any of them in your kernel, and the shared linker
  script `lib/easyos/linker.ld` points `ENTRY(_start)` at it.
- `easyos_init(fb)` checks the Limine base revision, initialises the
  framebuffer console and sets up the input layer. It returns `false` if the
  framebuffer is missing or unsupported. The minimal example omits the check
  for brevity; production kernels should test the return value.
- `_start` aligns the stack to the x86-64 ABI, calls `kmain()` and executes
  `cli; hlt` in a loop if `kmain()` returns, so a `void kmain(void)` does not
  need its own infinite loop. `_start` is weak, so an advanced kernel can
  still provide its own entry point if it wants to.
- Keyboard input is polled (`keyboard_poll()` inside `input_poll()`), so
  `kmain()` above needs no IDT, PIC or `sti`.
- `examples/minimal/main.c` is the only source file of the minimal kernel:
  no assembly file and no separate linker script are needed in your code.

When the program runs, it prints `Hello from easyOs!`, asks `Your name: `,
echoes what you type, prints `Hello, <name>!` after Enter and then halts.

## Examples

### Minimal kernel (`examples/minimal/`)

The folder contains a single file:

| File | Purpose |
|------|---------|
| `main.c` | The whole program in plain C: `easyos_init()`, console output, line input and a non-blocking input check |

Everything else needed to boot comes from the library: the linker script
`lib/easyos/linker.ld`, the Limine requests and the C `_start` entry point in
`lib/easyos/limine.c` (stack alignment, call `kmain()`, halt on return).
`build.bat` compiles `main.c`, links it with `libeasyos.a` and builds the
ISO.

### Shell demo (`examples/shell/`)

`shell.c` uses the same library and additionally links `interrupts.c`,
`interrupts.h` and `isr.S`, which install an IDT with exception reporting,
remap the legacy 8259 PIC to vectors `0x20..0x2F` and unmask IRQ1. This
shows the hardware interrupt path working alongside the polling fallback.
The shell demo is built into `build/shell.iso` (`run.bat shell`).

| Command | Action |
|---------|--------|
| `help`, `?` | Show available commands |
| `clear`, `cls` | Clear the framebuffer console |
| `echo <text>` | Print `<text>` back |
| `info`, `about` | Framebuffer, console, cursor and keyboard information |
| `keys`, `kbd`, `status` | Keyboard counters: IRQ1, scancodes, queued events/chars |
| `events`, `event` | Drain and print raw key events (arrows, F1-F12, modifiers) |
| `colors`, `colours` | Print the console colour palette |
| `tasks`, `todo` | Print suggested next steps |
| `halt` | Stop the CPU (`cli; hlt`; close the emulator window) |

Line editing in both examples: Backspace deletes a character, Ctrl+U clears
the current line, Ctrl+C cancels the line (the reader returns `false`) and
Enter submits it (`true`).

## Library reference

All public headers are in `include/easyos/`. The umbrella header is:

```c
#include <easyos/easyos.h>
```

### One-call setup (`easyos.h`)

```c
extern volatile struct limine_framebuffer_request framebuffer_request;

bool easyos_init(const struct limine_framebuffer *framebuffer);
```

- `easyos_init(fb)` checks `LIMINE_BASE_REVISION_SUPPORTED`, calls
  `console_init(fb)` and `input_init()`. It returns `false` if the protocol
  base revision is unsupported or the framebuffer cannot be used.
- `framebuffer_request` is defined by the library (`lib/easyos/limine.c`).
  It is a normal Limine request: `framebuffer_request.response` is filled by
  the bootloader before `kmain()` runs.
- The keyboard is ready immediately after `easyos_init()` using polling. No
  interrupt setup is required. If you want hardware IRQ1 as well, install an
  IDT that delivers IRQ1 to `keyboard_irq_handler()` and unmask IRQ1, as the
  shell example does.

### Console (`console.h`)

```c
struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];

if (!console_init(fb)) {
    /* no usable framebuffer */
}

console_clear();
console_write_line("Hello from EasyOs!");        // text + '\n'
console_write("no newline here");                // text without '\n'
console_putc('!');                               // one character
console_printf("fb: %llux%llu, %u bpp, %zu x %zu cells\n",
               (unsigned long long)fb->width, (unsigned long long)fb->height,
               (unsigned)fb->bpp, console_columns(), console_rows());

console_set_colors(CONSOLE_COLOR_CYAN, CONSOLE_DEFAULT_BACKGROUND);
console_write_line("coloured text");
console_reset_colors();

size_t row, column;
console_get_cursor(&row, &column);
console_set_cursor(0, 0);
console_set_cursor_visible(false);
```

| Function / symbol | Description |
|-------------------|-------------|
| `console_init(fb)` | Initialise from a Limine framebuffer. Accepts RGB framebuffers with 16, 24 or 32 bits per pixel. Returns `false` if missing or unsupported. Font scale is chosen automatically so the grid stays readable. |
| `console_is_ready()` | `true` after a successful `console_init()`. Drawing calls are no-ops before that. |
| `console_clear()` | Fill the screen with the current background colour and home the cursor. |
| `console_putc(c)` | Output one character. Handles `\n`, `\r`, `\t`, `\b` and `\f` (clear). |
| `console_write(text)` | Output a NUL-terminated string without adding a newline. `NULL` is ignored. |
| `console_write_line(text)` | Output a string followed by `\n`. `NULL` prints only the newline. |
| `console_newline()`, `console_backspace()` | Convenience wrappers. |
| `console_printf(fmt, ...)`, `console_vprintf(fmt, va_list)` | Formatted output streamed through `console_putc()`. Returns the number of characters produced. |
| `console_set_colors(fg, bg)`, `console_reset_colors()` | Set/restore colours. Values are `0xRRGGBB`. The default theme is defined by `CONSOLE_DEFAULT_FOREGROUND` and `CONSOLE_DEFAULT_BACKGROUND`. |
| `console_get_foreground()`, `console_get_background()` | Current colours. |
| `console_set_cursor(row, column)`, `console_get_cursor(&row, &column)` | Move/query the software cursor (clamped to the grid). |
| `console_set_cursor_visible(visible)` | Show or hide the underline cursor. |
| `console_columns()`, `console_rows()` | Console grid size in characters. |
| `console_cell_width()`, `console_cell_height()` | Pixel size of one character cell. |
| `CONSOLE_RGB(r, g, b)` | Build a `0xRRGGBB` colour from components. |
| `CONSOLE_COLOR_BLACK`, `RED`, `GREEN`, `YELLOW`, `BLUE`, `MAGENTA`, `CYAN`, `WHITE`, `GRAY` | Named palette colours. |

Supported `console_printf()` conversions: `%%`, `%c`, `%s`, `%d`, `%i`, `%u`,
`%x`, `%X`, `%p`, with the `-` and `0` flags, decimal field width, and the
length modifiers `l`, `ll` and `z` (`h` is accepted and ignored).

Supported control characters: `\n` (newline), `\r` (carriage return), `\t`
(tab to the next 4-column stop), `\b` (move back and erase within the current
line; it does not erase a prompt or wrap to the previous line) and `\f`
(clear). Printable ASCII 32-126 is rendered from the 8x8 font; other bytes are
skipped by `console_putc()` (or drawn as `?` when written directly into the
cell buffer). The console keeps a cell buffer with colours, so changing
colours never repaints existing text, and scrolling shifts pixels together
with the cell buffer.

#### High-level input helpers in `console.h`

These thin wrappers let simple programs use only `console.h`. The keyboard is
initialised automatically on first use (lazy init), so they work after
`easyos_init()` or even after `console_init()` alone.

| Function | Description |
|----------|-------------|
| `console_read_line(buffer, capacity)` | Blocking line editor. Echoes into the console, supports Backspace, Ctrl+U and Ctrl+C, returns `true` on Enter (result is NUL-terminated without `\n`) or `false` on Ctrl+C. |
| `console_read_char()` | Blocking: wait for and return the next cooked character. |
| `console_has_input()` | Non-blocking: is a cooked character waiting? |
| `console_try_read_char(&c)` | Non-blocking: read one cooked character, returns `false` if the queue is empty. |
| `console_try_read_event(&event)` | Non-blocking: read one raw `struct input_event` (arrows, F-keys, modifiers), returns `false` if empty. |

### Input layer (`input.h`)

The keyboard driver pushes input into two independent views of the same
stream:

- **Raw events** - `struct input_event { key_code_t key; char ch; uint8_t modifiers; uint8_t reserved; }`
  with full information about arrows, F1-F12, Enter, Backspace, Tab, and so on.
- **Cooked characters** - printable ASCII plus `\n`, `\b`, `\t`, ESC and Ctrl
  codes, ready for text processing.

```c
char c;
if (input_has_char()) {                 // non-blocking: was something typed?
    if (input_try_read_char(&c)) { /* use c */ }
}

struct input_event ev;
if (input_has_event()) {                // non-blocking: is an event waiting?
    if (input_try_read_event(&ev)) {
        console_printf("key=%s ch=0x%02x mods=0x%02x\n",
                       key_name(ev.key), (unsigned)(unsigned char)ev.ch,
                       (unsigned)ev.modifiers);
    }
}

char line[128];
if (input_read_line(line, sizeof(line))) {
    /* Enter submitted the line */
}
```

| Function | Description |
|----------|-------------|
| `input_init()` | Reset the queues and initialise the keyboard driver. Optional: the first use of any input reader triggers lazy initialisation if this has not been called. |
| `input_poll()` | Poll the keyboard hardware for pending bytes. Called automatically by all readers. |
| `input_push_event(event)` | Inject an event from another keyboard driver (for example a future USB HID driver). IRQ-safe. Put the printable/control character in `event.ch` to also add it to the cooked stream. |
| `input_pending_events()`, `input_has_event()`, `input_try_read_event(&ev)`, `input_wait_event()` | Raw event queue access. |
| `input_pending_chars()`, `input_has_char()`, `input_try_read_char(&c)`, `input_getchar()` | Cooked character queue access. |
| `input_read_line(buffer, capacity)` | Blocking line editor with echo into the console. Returns `true` on Enter, `false` on Ctrl+C, or immediately `false` if `buffer == NULL` or `capacity == 0`. |
| `key_name(key)` | Human-readable name of a `key_code_t`, useful for debug output. |

Key codes include `KEY_CHAR`, `KEY_ENTER`, `KEY_BACKSPACE`, `KEY_TAB`,
`KEY_ESCAPE`, `KEY_DELETE`, `KEY_INSERT`, `KEY_UP`, `KEY_DOWN`, `KEY_LEFT`,
`KEY_RIGHT`, `KEY_HOME`, `KEY_END`, `KEY_PAGE_UP`, `KEY_PAGE_DOWN`,
`KEY_F1`-`KEY_F12` and `KEY_UNKNOWN`.

Modifier bits in `event.modifiers`: `INPUT_MOD_SHIFT`, `INPUT_MOD_CTRL`,
`INPUT_MOD_ALT`, `INPUT_MOD_CAPS_LOCK`.

Queue capacities: 64 raw events (when full, the oldest event is dropped so
the newest are kept) and 128 cooked characters. Pick either the raw queue or
the character queue to consume in a loop; pushing into one never removes data
from the other. A program that only reads characters (like the shell demo)
lets the raw event queue fill up; the `events` command drains it.

### Keyboard driver (`keyboard.h`)

```c
bool keyboard_init(void);             // configure i8042 and enable scanning
bool keyboard_is_ready(void);
void keyboard_poll(void);             // drain bytes from the controller
void keyboard_irq_handler(void);      // call from the IRQ1 stub
uint64_t keyboard_irq_count(void);    // diagnostic counters
uint64_t keyboard_scancode_count(void);
```

`keyboard_init()` configures the i8042 controller (port 1, IRQ1, translation
from scancode set 2 to set 1), sends `0xF4` (enable scanning) and returns
`true` when the keyboard acknowledges it. The decoder handles scancode set 1,
the `E0` prefix, the Pause (`E1`) sequence, left/right Shift, Ctrl and Alt,
Caps Lock, Enter (including the numeric keypad Enter), arrows, Home/End,
Insert/Delete, Page Up/Down, F1-F12, and the US QWERTY layout. The numeric
keypad always produces digits (Num Lock state is not tracked).

`keyboard_poll()` is called on every input read, so typing still works when
interrupts are disabled, not configured, or an IRQ is lost. `keyboard_irq_handler()`
is called from the IRQ1 stub when interrupts are enabled; `build/shell.iso`
shows a working setup with IDT + 8259 PIC. The IRQ1 and scancode counters
are shown by the shell's `info` and `keys` commands.

### Strings (`string.h`)

Freestanding implementations with no libc dependency:

`memset`, `memcpy`, `memmove`, `memcmp`, `strlen`, `strcmp`, `strncmp`,
`strcpy`, `strncpy`.

### CPU helpers (`cpu.h`)

Header-only inline helpers:

- `irq_save()` / `irq_restore(flags)` - save RFLAGS and disable interrupts,
  then restore.
- `irq_enable()`, `irq_disable()` - `sti` / `cli`.
- `cpu_pause()`, `cpu_halt()` - `pause` / `hlt`.
- `inb(port)`, `outb(port, value)` - port I/O.
- `io_wait()` - short delay through port `0x80` for legacy devices such as
  the 8259 PIC.

## Using EasyOs in your own kernel

1. Copy `include/easyos/` and `lib/` into your project, or build
   `libeasyos.a` with the flags from `build.bat` and link it.
2. Provide `limine.h` (see "Getting Limine") on your include path.
3. Link with the shared linker script `lib/easyos/linker.ld`. It defines
   `ENTRY(_start)` and must `KEEP` the `.limine_requests_start`,
   `.limine_requests` and `.limine_requests_end` input sections and place the
   kernel in the topmost 2 GiB (`0xffffffff80000000`). The C `_start` entry
   point comes from `lib/easyos/limine.c`; if you define your own strong
   `_start`, it overrides the library's weak one.
4. Do **not** define your own `framebuffer_request` / base revision / request
   markers if you use the library's `easyos_init()` and `framebuffer_request`.
   If you need additional Limine requests, put them in
   `__attribute__((used, section(".limine_requests")))` - the library already
   provides the start/end markers around all requests in that section.
5. Include `<easyos/easyos.h>` and call `easyos_init(fb)` from `kmain()`.
6. Tell Limine to boot your ELF in `limine.conf`:

   ```conf
   timeout: 0

   /EasyOs
       protocol: limine
       path: boot():/boot/easyos.elf
       resolution: 1280x800x32
   ```

   `build.bat` copies `limine.conf` to `/boot/limine/limine.conf` on the ISO,
   puts the kernel at `/boot/easyos.elf`, the Limine files under
   `/boot/limine/`, and `BOOTX64.EFI` under `/EFI/BOOT/`.

## Technical notes

- **Limine protocol**: base revision 4 (`LIMINE_BASE_REVISION(4)`). Limine
  12.x supports revisions 0-6, but base revision 5 and later enable the local
  APIC and mask legacy interrupt sources, so IRQ1 from the 8259 PIC does not
  arrive without IOAPIC setup. Base revision 4 keeps the classic PIC + IRQ1
  path working with no extra code. The minimal example polls the keyboard
  and would work with a newer base revision too; the shell example uses IRQ1.
  Upgrading to base revision 6 + LAPIC/IOAPIC is a future task.
- **Entry point**: Limine jumps to `_start`, a C function in
  `lib/easyos/limine.c`. It aligns `rsp` to 16 bytes, calls `kmain()` and
  loops on `cli; hlt` if `kmain()` returns. No assembly file is needed for a
  normal kernel. `examples/shell/shell.c` on top of `easyos_init()` calls
  `interrupts_init()` (IDT + remapped PIC with all IRQs masked) and
  `interrupts_enable()` (unmask IRQ1 and `sti`).
- **IDT and exceptions (shell example only)**: 48 vectors (32 CPU exceptions
  + 16 IRQs), stubs in `examples/shell/isr.S`, a shared `interrupt_frame`.
  CPU exceptions print a red report (`vector`, `error code`, `rip`, `cs`,
  `rflags`, `rsp`, ...) and halt the CPU. Spurious IRQ7/IRQ15 are detected by
  reading the PIC ISR and do not corrupt EOI handling. The minimal example
  does not link this code.
- **Compiler flags**: `-target x86_64-unknown-none-elf -ffreestanding
  -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-common
  -mcmodel=kernel -mno-red-zone -mno-sse -mno-mmx -mno-80387
  -ffunction-sections -fdata-sections -Wall -Wextra -Werror`. Linking uses
  `ld.lld -nostdlib -static -z max-page-size=0x1000 -z noexecstack
  --gc-sections`.
- **Font**: `lib/console/font8x8.h` contains `font8x8_basic` by Daniel Hepper
  (public domain, based on the IBM VGA 8x8 font by Marcel Sondaar). Bit 0 of
  each row byte is the leftmost pixel.
- **Console geometry**: a static `200 x 100` cell buffer (no heap). The font
  scale is chosen so at least 80x25 characters fit; for example at
  1280x800x32 the console is 80x50 cells at 16x16 px, and at 1024x768 it is
  128x96 cells at 8x8 px. The framebuffer pixel format is written as
  `uint32_t` (32 bpp), 3 channel bytes (24 bpp) or `uint16_t` (16 bpp), with
  colours converted through the framebuffer channel masks.
- **No allocation**: all buffers (console cells, input queues, IDT in the
  shell example, the stack) are static or supplied by Limine.
- **ISO layout**: `/boot/limine/limine.conf`, `/boot/limine/limine-bios.sys`,
  `/boot/limine/limine-bios-cd.bin`, `/boot/limine/limine-uefi-cd.bin`,
  `/boot/easyos.elf`, `/EFI/BOOT/BOOTX64.EFI`. The ISO is hybrid, so it boots
  from CD-ROM in BIOS and UEFI (OVMF) QEMU.

## Known limitations

- PS/2 keyboard only (i8042). There is no USB HID/xHCI driver yet, so on
  modern machines a USB keyboard may only work if firmware provides PS/2
  emulation.
- ASCII 32-126 only; no Polish diacritics, UTF-8 or CP852 glyphs.
- No timer (PIT/APIC), so no `sleep`, `uptime` or blinking cursor.
- `console_read_line()` / `input_read_line()` have no arrow-key editing or
  history. Backspace on a wrapped line removes a character from the buffer
  but does not move the cursor back to the previous row.
- No ANSI/VT100 escape sequences, scrollback buffer or reverse scrolling.
- Base revision 4 with the 8259 PIC instead of base revision 6 with
  APIC/IOAPIC; no SMP support.
- `halt` in the shell example stops the CPU but does not power off the
  machine (no ACPI poweroff); close the emulator window.

Most of these are tracked in the [Roadmap / TODO](#roadmap--todo) section
below, together with the larger features that could be added next.

## Status and testing

Tested on QEMU 11.1.94 with BIOS and UEFI (OVMF) boot:

- 1280x800x32 (80x50 cells, 16x16 px) and 1024x768 at 24 and 16 bpp
  (128x96 cells, 8x8 px),
- typing, Shift, Caps Lock, Backspace, Ctrl+U, Ctrl+C, Enter,
- raw key events: arrows and F1 through the shell's `events` command,
- shell `keys` counters increasing with IRQ1 interrupts,
- `help`, `echo`, `clear`, `colors`, `tasks`, `info`, `keys`, `events`,
  unknown commands and scrolling past 50 lines,
- minimal kernel (`easyos.iso`): line input and echo without IDT, PIC or
  interrupts (polling only),
- shell example (`build/shell.iso`): same library plus IDT/PIC/IRQ1.

## Roadmap / TODO

Ideas and planned work, roughly in order of usefulness. Nothing here is
promised; contributions and pull requests are welcome. The list doubles as a
"what could be added next" guide for anyone building on EasyOs.

### Hardware and modern boot

- [ ] **USB HID / xHCI keyboard** (and mouse): PCI enumeration (ECAM), xHCI
      init, slot/transfer rings, HID report descriptor parsing, Usage ID →
      `key_code_t` mapping, events injected through `input_push_event()`.
      Goal: a USB keyboard works on `-M q35` without PS/2 emulation.
- [ ] **Limine base revision 6 + LAPIC/IOAPIC**: move from the 8259 PIC to the
      IOAPIC (ACPI MADT parsing, redirection table), EOI through the LAPIC,
      keep IRQ1 working for PS/2. Goal: `keys` still shows IRQ1 increasing on
      base revision 6.
- [ ] **ACPI poweroff / reset**: make `halt` actually power the machine off
      (FADT + PM1a_CNT, or QEMU port `0x604`) and add a `reboot` command.
- [ ] **PS/2 mouse driver (IRQ12)**: detection, data streaming, 3/4-byte
      packets with scroll wheel, motion and button events.
- [ ] **COM1 (16550 UART)**: serial debug output and input, `console_printf()`
      over the serial port, useful with `-serial stdio`.
- [ ] **Multiboot2 / other boot protocols** in addition to Limine, so the
      library can be reused with GRUB.

### Time and reliability

- [ ] **PIT / HPET / LAPIC timer**: periodic tick, tick counter, `sleep_ms()`,
      `time_ms()`, a blinking software cursor, `uptime` in `info`.
- [ ] **Key repeat and full Num Lock**: timer-driven key repeat, Num Lock
      tracking, correct numeric keypad in both states, Num/Scroll Lock in
      events and optionally the keyboard LEDs (`0xED`).
- [ ] **Complete exception handling**: IST for #DF, #NMI, #MC and #DB; full
      general-purpose register dump; #PF reporting with CR2; recovering from
      #BP into a debugger.
- [ ] **Kernel memory protection**: NX/W^X for sections, CR0.WP, SMEP/SMAP
      when available, a guard page below the kernel stack, and a real kernel
      stack in `.bss` instead of the bootloader stack.
- [ ] **Early boot error screen**: print a readable message (e.g. via VGA text
      mode) when there is no framebuffer or the base revision is unsupported,
      instead of silently halting.

### Memory and system layer

- [ ] **Limine memory map**: `memmap` request, usable-region detection, a
      simple physical memory manager (bitmap or free-list of 4 KiB pages).
- [ ] **Page tables and mapping**: own page tables, mapping the framebuffer
      and MMIO, `mmap`/`munmap` in the kernel, NX for data.
- [ ] **Kernel heap**: `kmalloc` / `kfree` / `krealloc` (slab or a simple
      free-list), stress tests, out-of-memory handling.
- [ ] **Modules and command line**: Limine `module` and `cmdline` requests,
      loading modules (future drivers or an initramfs image).
- [ ] **VFS and disks**: a small VFS (mount, open, read), a disk driver
      (AHCI/NVMe/virtio-blk), a read-only filesystem (FAT32 or a custom one),
      loading files from the ISO.
- [ ] **ELF loader**: load user-mode programs, apply relocations, map
      segments, set up a user stack.

### Processes and user mode

- [ ] **GDT/TSS and ring 3**: own GDT, TSS with RSP0/IST, switching to user
      mode (`iretq`), system calls (`syscall` or `int 0x80`).
- [ ] **Scheduler**: processes/threads, context switching, timer-driven
      preemption, `sleep`, `yield`, `exit`, `wait`.
- [ ] **Syscall API**: `read`, `write`, `open`, `close`, `exit`,
      `fork`/`exec` (or a simpler `spawn`), `brk`/`mmap`.
- [ ] **User programs**: a simple ring-3 shell, test programs (echo, help),
      and a shared mini-libc.
- [ ] **SMP**: start APs through the Limine `mp` request / LAPIC INIT-SIPI,
      per-CPU structures, spinlocks, IOAPIC routing across CPUs.

### Console, fonts and languages

- [ ] **Polish keyboard layout**: software layout with dead keys and AltGr
      for ą/ć/ę/ł/ń/ó/ś/ź/ż, US/PL switching (shortcut or a `layout pl`
      command), full Shift/Caps Lock coverage.
- [ ] **UTF-8 + CP852**: decode multi-byte sequences, map them to glyphs,
      handle invalid sequences, and accept `const char *` in UTF-8.
- [ ] **8x16 font with national characters**: add ą ć ę ł ń ó ś ź ż (and
      capitals), optionally a proportional font or selectable size, plus a
      glyph test screen.
- [ ] **Other code pages**: CP437/CP852 compatibility mode, box-drawing and
      pseudo-graphics characters.
- [ ] **Configurable cursor**: blinking software cursor driven by a timer,
      underline or block shape, hide/show through the API (already partly
      there).

### Line editor and shell

- [ ] **Command history** (up/down arrows), in-place editing (left/right,
      Home/End, Delete), inserting in the middle of a line.
- [ ] **Readline-style shortcuts**: Ctrl+A/E/W/K/L/P/N, Ctrl+D, Alt+B/F,
      driven by raw key events instead of characters.
- [ ] **Wrapped-line editing**: Backspace on a wrapped line moves the cursor
      back to the previous row (the buffer already works; only the cursor
      does not).
- [ ] **Scrollback**: an off-screen history buffer, PageUp/PageDown (or
      Shift+PageUp) scrolling, and a way back to the live screen.
- [ ] **ANSI/VT100**: CSI sequence parser (16/256/truecolor, cursor
      positioning, clear screen/line, save/restore cursor), alternate screen
      buffer.
- [ ] **More shell commands**: `uptime`, `meminfo`, `layout`, `font`,
      `hexdump`, `reboot`, `history`, `sleep`, `repeat`, Tab completion.
- [ ] **Global shortcuts**: Ctrl+Alt+Del to reboot, Ctrl+L to clear, F1 for
      help.

### Tooling and quality

- [ ] **Automated QEMU tests**: a Python script (HMP `sendkey` + `screendump`
      or QMP) run after `build.bat`; BIOS and UEFI boot tests, commands,
      keys, "no panic" checks, screen or memory-marker comparison.
- [ ] **Host-side unit tests**: `lib/string`, `lib/console` (on a fake
      framebuffer), the `printf` parser, the scancode decoder and the input
      queues, compiled with a normal host `clang`.
- [ ] **CI**: a workflow (Windows runner) with LLVM, xorriso and QEMU that
      builds the ISO and runs a smoke test.
- [ ] **Diagnostics**: panic exit code through QEMU `isa-debug-exit`, port
      `0xE9` / debugcon markers, boot logs.
- [ ] **Console performance**: faster `fill_rect` (whole rows instead of a
      per-pixel loop), double buffering, selective redraw, scroll-time
      measurements.
- [ ] **More framebuffer formats**: 8 bpp/palette or other models Limine may
      return, screens larger than `CONSOLE_MAX_*`, and dynamic cell-buffer
      allocation once a heap exists.
- [ ] **API documentation**: Doxygen-style comments, more examples in
      `examples/`, a changelog and versioning.
- [ ] **Repository hygiene**: a `format`/`lint` script (clang-format,
      clang-tidy) and a release process.

### Smaller fixes

- [ ] Right Alt does not act as AltGr yet (it is only `INPUT_MOD_ALT`).
- [ ] The numeric keypad ignores Num Lock (always digits in the
      non-extended path).
- [ ] `console_putc()` ignores control bytes other than `\n \r \t \b \f`
      (for example `\a`, `\v`); no bell.
- [ ] `keyboard_poll()` reads at most 64 bytes per call; process the
      controller in a loop for very fast typing.
- [ ] A program that only reads characters (like the shell) never drains the
      raw event queue, so it stays full (64 events). Consider an option to
      disable the raw queue or drop the oldest entries.
- [ ] `limine.conf` hardcodes `1280x800x32`; there is no mode-selection menu
      or per-user configuration.
- [ ] No handling of hardware-level critical errors (MCE, watchdog).

## License

- EasyOs source code: GPLv2 (see `LICENSE`).
- `lib/console/font8x8.h`: public domain (Daniel Hepper / Marcel Sondaar).
- Limine (not included in this repository): BSD-2-Clause. See the Limine
  release for its `LICENSE`, `3RDPARTY.md` and `COPYING.MinGW-w64-runtime.txt`
  files.
