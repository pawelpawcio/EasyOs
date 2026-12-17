# third_party

EasyOs does not redistribute Limine. The build scripts expect the Limine
bootloader binaries and the `limine.h` protocol header in this directory:

```
third_party/
└─ limine/                  (ignored by git)
   ├─ BOOTX64.EFI           UEFI x86-64 bootloader
   ├─ limine.exe            Limine host tool (Windows x86, for bios-install)
   ├─ limine-bios.sys       BIOS stage 2
   ├─ limine-bios-cd.bin    BIOS CD boot image
   ├─ limine-uefi-cd.bin    UEFI CD boot image
   └─ limine.h              Limine boot protocol header
```

## Where to get the files

Tested with **Limine v12.12.0**.

1. Download `limine-binary.zip` from the Limine release page:

   <https://github.com/limine-bootloader/limine/releases/download/v12.12.0/limine-binary.zip>

   Extract it, then copy these files from `limine-binary/` into
   `third_party/limine/`:

   - `BOOTX64.EFI`
   - `limine-bios.sys`
   - `limine-bios-cd.bin`
   - `limine-uefi-cd.bin`
   - `limine-tool-windows-x86/limine.exe`

2. Download the Limine protocol header `limine.h` and save it as
   `third_party/limine/limine.h`:

   <https://raw.githubusercontent.com/limine-bootloader/limine-protocol/trunk/include/limine.h>

The `third_party/limine/` directory is listed in `.gitignore`, so these
files stay local and are not committed to the repository.

Limine is distributed under the BSD-2-Clause license; the binary release
also contains its own `LICENSE`, `3RDPARTY.md` and
`COPYING.MinGW-w64-runtime.txt` files.
