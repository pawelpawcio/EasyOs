/*
 * easyos - EasyOs command line tool (Windows host program).
 *
 * This is the 'easyos' command that install.bat installs into
 * %LOCALAPPDATA%\EasyOs\bin and adds to PATH. It provides:
 *
 *   easyos doctor             check that every required tool is installed
 *   easyos init [folder]      create a project folder (kernel\ + installer\ + .vscode)
 *   easyos build [clean]      compile kernel\ + installer\ (like build.bat)
 *   easyos run [disk]         build + start QEMU (like run.bat)
 *   easyos run bootdisk       boot the project disk image directly
 *   easyos help | version
 *
 * 'easyos init' splits the project into two code folders: kernel\ holds
 * the OS kernel (the examples/minimal style program) and installer\ holds
 * the installer, a small program with two commands: 'format' (MBR + boot +
 * data partitions) and 'install' (writes the kernel compiled from kernel\,
 * the Limine files and the BIOS boot code to the disk's boot partition). 'easyos build' compiles both
 * folders into build\easyos.elf and build\installer.elf and packs
 * build\easyos.iso, which boots the installer and carries the kernel as
 * the Limine module "easyos-kernel"; the installer's 'install' command
 * writes that kernel to the disk, so the installed disk boots the kernel,
 * never the installer. Projects that still have a single main.c in the
 * root (the old layout) keep building the old way: that kernel installs
 * itself.
 *
 * A project also has a files\ folder for arbitrary data files: 'easyos
 * build' packs everything under files\ into build\files.bin and carries it
 * on the ISO as the Limine module "easyos-files"; the installer's
 * 'install' command copies those files onto the disk's data partition
 * (easyos_install_files()), keeping their folder structure at its root -
 * the boot partition only ever receives the kernel and the Limine files.
 *
 * 'easyos build' / 'easyos run' work on the project in the current
 * directory and use the EasyOs SDK installed by install.bat (prebuilt
 * libeasyos.a, public headers, the shared linker script and the Limine
 * files under %LOCALAPPDATA%\EasyOs).
 *
 * Compile (host build, same flags as the other host tools):
 *   clang -O2 -Wall -Wextra -Werror tools\easyos.c -o dist\easyos.exe
 */

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EASYOS_VERSION "1.3.1"
#define PATH_BUF 1024
#define CMD_BUF 8192

/* -------------------------------------------------------------------------- */
/* Global state                                                                */
/* -------------------------------------------------------------------------- */

static char g_root[PATH_BUF];       /* %LOCALAPPDATA%\EasyOs             */
static char g_include[PATH_BUF];    /*   include\                        */
static char g_lib_a[PATH_BUF];      /*   lib\libeasyos.a                 */
static char g_linker[PATH_BUF];     /*   lib\easyos\linker.ld            */
static char g_limine_dir[PATH_BUF]; /*   third_party\limine              */

static struct {
    char clang[PATH_BUF];
    char lld[PATH_BUF];
    char ar[PATH_BUF];
    char xorriso[PATH_BUF];
} g_tools;

/* Limine files every build needs (third_party\README.md). */
static const char *LIMINE_FILES[] = {
    "limine.exe",
    "limine.h",
    "limine-bios.sys",
    "limine-bios-cd.bin",
    "limine-uefi-cd.bin",
    "BOOTX64.EFI",
};
#define LIMINE_FILE_COUNT ((int)(sizeof(LIMINE_FILES) / sizeof(LIMINE_FILES[0])))

/* -------------------------------------------------------------------------- */
/* Embedded templates (used by 'easyos init' and 'easyos build')               */
/* -------------------------------------------------------------------------- */

static const char TEMPLATE_KERNEL_MAIN_C[] =
"/*\n"
" * EasyOs kernel - created by 'easyos init' (the kernel\\ half of the project).\n"
" *\n"
" * Based on examples/minimal from the EasyOs library. After the one-call\n"
" * easyos_init() the console and keyboard libraries behave like a tiny\n"
" * stdio: console_write_line(), console_printf(), console_read_line() and\n"
" * console_has_input()/console_try_read_char() are all you need.\n"
" *\n"
" * No IDT, PIC or interrupt setup is required: the PS/2 keyboard is polled\n"
" * on demand. Limine's framebuffer request, request markers and the C entry\n"
" * point (_start) all come from the library, so this file is the entire\n"
" * kernel.\n"
" *\n"
" * 'easyos build' compiles this folder into the kernel that the installer\n"
" * (installer\\main.c) writes to the disk; the installed disk boots it.\n"
" */\n"
"#include <easyos/easyos.h>\n"
"\n"
"void kmain(void) {\n"
"    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];\n"
"\n"
"    easyos_init(fb);                        // console + keyboard in one call\n"
"\n"
"    console_clear();\n"
"    console_write_line(\"Hello from easyOs!\");\n"
"\n"
"    char name[64];\n"
"    console_write(\"Your name: \");\n"
"    console_read_line(name, sizeof(name));  // echo + Backspace + Ctrl+U/C\n"
"    console_printf(\"Hello, %s!\\n\", name);\n"
"\n"
"    if (console_has_input()) {              // non-blocking check: did the user type?\n"
"        char c;\n"
"        console_try_read_char(&c);\n"
"    }\n"
"}\n";

static const char TEMPLATE_INSTALLER_MAIN_C[] =
"/*\n"
" * EasyOs installer - created by 'easyos init' (the installer\\ half).\n"
" *\n"
" * Booted from the build ISO ('easyos build' / 'easyos run'). It is a small\n"
" * installer with two commands:\n"
" *\n"
" *   format [label]   MBR + boot (16 MiB) + data partitions on the first\n"
" *                    ATA disk\n"
" *   install          write the kernel compiled from kernel\\, the Limine\n"
" *                    files and the BIOS boot code to that disk's boot\n"
" *                    partition, plus the data files packed from the\n"
" *                    project's files\\ folder onto its data partition\n"
" *\n"
" * The kernel ELF arrives as the Limine module \"easyos-kernel\" (see the\n"
" * module_path lines of the ISO limine.conf), so 'install' always installs\n"
" * the kernel that 'easyos build' compiled from the kernel\\ folder - never\n"
" * this installer itself. The files under files\\ arrive as the module\n"
" * \"easyos-files\" and are copied onto the data partition at its root,\n"
" * keeping their folder structure (easyos_install_files()). After a\n"
" * successful install the installer rewrites /boot/limine/limine.conf so\n"
" * the installed disk boots the kernel; then 'easyos run bootdisk' starts\n"
" * it.\n"
" */\n"
"#include <easyos/easyos.h>\n"
"\n"
"/*\n"
" * The limine.conf written to the installed disk. It boots the kernel\n"
" * (/boot/easyos.elf) instead of this installer, and passes the same boot\n"
" * files as modules, so a refresh install can run from the installed\n"
" * system as well.\n"
" */\n"
"static const char INSTALLED_LIMINE_CONF[] =\n"
"\"# Limine configuration of the installed EasyOs disk (written by the installer).\\n\"\n"
"\"# It boots the kernel at /boot/easyos.elf and passes the boot files as\\n\"\n"
"\"# modules, so the installed system can refresh itself later.\\n\"\n"
"\"\\n\"\n"
"\"timeout: 0\\n\"\n"
"\"\\n\"\n"
"\"/EasyOs\\n\"\n"
"\"    protocol: limine\\n\"\n"
"\"    path: boot():/boot/easyos.elf\\n\"\n"
"\"    cmdline: console=framebuffer\\n\"\n"
"\"    resolution: 1280x800x32\\n\"\n"
"\"\\n\"\n"
"\"    module_path: boot():/boot/easyos.elf\\n\"\n"
"\"    module_string: easyos-kernel\\n\"\n"
"\"    module_path: boot():/boot/limine/limine.conf\\n\"\n"
"\"    module_string: limine-conf\\n\"\n"
"\"    module_path: boot():/boot/limine/limine-bios.sys\\n\"\n"
"\"    module_string: limine-bios-sys\\n\"\n"
"\"    module_path: boot():/boot/limine/limine-bios.bin\\n\"\n"
"\"    module_string: limine-bios-boot\\n\"\n"
"\"    module_path: boot():/EFI/BOOT/BOOTX64.EFI\\n\"\n"
"\"    module_string: uefi-loader\\n\";\n"
"\n"
"static void print_help(void) {\n"
"    console_write_line(\"EasyOs installer - commands:\");\n"
"    console_write_line(\"  help            show this help\");\n"
"    console_write_line(\"  format [label]  format the first ATA disk (MBR + boot + data)\");\n"
"    console_write_line(\"  install         install the kernel and data files\");\n"
"    console_write_line(\"                  from the build ISO onto the disk\");\n"
"    console_write_line(\"                  (format it first if needed)\");\n"
"}\n"
"\n"
"static struct block_device *first_disk(void) {\n"
"    if (ata_disk_count() <= 0) {\n"
"        console_write_line(\"No ATA disk found.\");\n"
"        console_write_line(\"Start the installer with a disk attached: easyos run disk\");\n"
"        return NULL;\n"
"    }\n"
"    return ata_disk(0);\n"
"}\n"
"\n"
"static void do_format(const char *label) {\n"
"    struct block_device *disk = first_disk();\n"
"    if (disk == NULL) {\n"
"        return;\n"
"    }\n"
"    console_printf(\"Formatting %s (%llu MiB): boot (16 MiB) + data partitions...\\n\",\n"
"                   disk->name,\n"
"                   (unsigned long long)(block_size_bytes(disk) / (1024u * 1024u)));\n"
"    if (!fs_format(disk, label)) {\n"
"        console_write_line(\"Format failed: the disk is read-only, too small, or a write did not complete.\");\n"
"        return;\n"
"    }\n"
"    struct block_device *mounted = fs_device();\n"
"    console_printf(\"Formatted: %s on %s, %llu MiB free.\\n\", fs_type(),\n"
"                   mounted != NULL ? mounted->name : \"?\",\n"
"                   (unsigned long long)(fs_free_bytes() / (1024u * 1024u)));\n"
"}\n"
"\n"
"static void do_install(void) {\n"
"    struct block_device *disk = first_disk();\n"
"    if (disk == NULL) {\n"
"        return;\n"
"    }\n"
"    console_write_line(\"Installing the kernel from the build ISO onto the disk...\");\n"
"    if (!easyos_install(disk)) {\n"
"        console_printf(\"Install failed: %s\\n\", easyos_install_error());\n"
"        console_write_line(\"Format the disk first with 'format' when it is not ready.\");\n"
"        return;\n"
"    }\n"
"\n"
"    /*\n"
"     * easyos_install() copied the ISO's limine.conf, which boots this\n"
"     * installer. Replace it with the conf that boots the installed kernel\n"
"     * (fs_write_file() flushes the disk itself).\n"
"     */\n"
"    if (!fs_write_file(\"/boot/limine/limine.conf\", INSTALLED_LIMINE_CONF,\n"
"                       sizeof(INSTALLED_LIMINE_CONF) - 1u)) {\n"
"        console_write_line(\"Warning: could not rewrite /boot/limine/limine.conf.\");\n"
"        return;\n"
"    }\n"
"\n"
"    /*\n"
"     * Copy the data files packed from the project's files\\ folder onto\n"
"     * the disk's data partition (easyos_install_files() mounts it, finds\n"
"     * the \"easyos-files\" module, recreates the folder structure at the\n"
"     * volume root and returns the file count, or -1 with\n"
"     * easyos_install_files_error()).\n"
"     */\n"
"    int extra_files = easyos_install_files(disk);\n"
"    if (extra_files < 0) {\n"
"        console_printf(\"Warning: the data files were not installed: %s\\n\",\n"
"                       easyos_install_files_error());\n"
"    } else if (extra_files > 0) {\n"
"        console_printf(\"Installed %d extra file(s) onto the disk.\\n\",\n"
"                       extra_files);\n"
"    }\n"
"    console_printf(\"EasyOs installed on %s. Boot it with: easyos run bootdisk\\n\",\n"
"                   disk->name);\n"
"}\n"
"\n"
"static char ascii_lower(char character) {\n"
"    if (character >= 'A' && character <= 'Z') {\n"
"        return (char)(character - 'A' + 'a');\n"
"    }\n"
"    return character;\n"
"}\n"
"\n"
"/* Case-insensitive match of the first word on the line. */\n"
"static bool command_is(const char *line, const char *name) {\n"
"    while (*line == ' ' || *line == '\\t') {\n"
"        line++;\n"
"    }\n"
"    while (*name != '\\0') {\n"
"        if (ascii_lower(*line) != ascii_lower(*name)) {\n"
"            return false;\n"
"        }\n"
"        line++;\n"
"        name++;\n"
"    }\n"
"    return *line == '\\0' || *line == ' ' || *line == '\\t';\n"
"}\n"
"\n"
"/* Text after the first word, with leading spaces skipped. */\n"
"static const char *command_argument(const char *line) {\n"
"    while (*line != '\\0' && *line != ' ' && *line != '\\t') {\n"
"        line++;\n"
"    }\n"
"    while (*line == ' ' || *line == '\\t') {\n"
"        line++;\n"
"    }\n"
"    return line;\n"
"}\n"
"\n"
"static void execute_command(const char *line) {\n"
"    while (*line == ' ' || *line == '\\t') {\n"
"        line++;\n"
"    }\n"
"    if (*line == '\\0') {\n"
"        return;\n"
"    }\n"
"    if (command_is(line, \"help\") || command_is(line, \"?\")) {\n"
"        print_help();\n"
"    } else if (command_is(line, \"format\") || command_is(line, \"fmt\")) {\n"
"        do_format(command_argument(line));\n"
"    } else if (command_is(line, \"install\")) {\n"
"        do_install();\n"
"    } else {\n"
"        console_printf(\"Unknown command: '%s' (type 'help')\\n\", line);\n"
"    }\n"
"}\n"
"\n"
"void kmain(void) {\n"
"    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];\n"
"\n"
"    easyos_init(fb);                        // console + keyboard in one call\n"
"\n"
"    console_clear();\n"
"    console_set_colors(CONSOLE_COLOR_CYAN, CONSOLE_DEFAULT_BACKGROUND);\n"
"    console_write_line(\"  easyOs installer\");\n"
"    console_reset_colors();\n"
"    console_write_line(\"  Booted from the build ISO. 'install' writes the kernel\");\n"
"    console_write_line(\"  compiled from kernel\\\\ onto a formatted disk, and copies\");\n"
"    console_write_line(\"  the project's files\\\\ data files with it.\");\n"
"    console_putc('\\n');\n"
"\n"
"    /* Mount a disk that is already formatted, so 'install' can refresh it. */\n"
"    fs_init();\n"
"\n"
"    char line[128];\n"
"    for (;;) {\n"
"        console_set_colors(CONSOLE_COLOR_GREEN, CONSOLE_DEFAULT_BACKGROUND);\n"
"        console_write(\"install> \");\n"
"        console_reset_colors();\n"
"        if (console_read_line(line, sizeof(line))) {\n"
"            execute_command(line);\n"
"        }\n"
"    }\n"
"}\n";

/* Sample file written into the project's files\ folder by 'easyos init'. */
static const char TEMPLATE_FILES_WELCOME[] =
"This file lives in the project's files\\ folder.\n"
"\n"
"'easyos build' packs everything under files\\ into build\\files.bin and\n"
"carries it on the ISO as the Limine module \"easyos-files\"; the installer's\n"
"'install' command then copies these files onto the disk at the volume root,\n"
"recreating the folder structure (files\\docs\\a.txt becomes /docs/a.txt).\n"
"\n"
"Put any data files your system needs here - they are installed along with\n"
"the kernel. Keep the names simple (ASCII, no special characters).\n";

static const char TEMPLATE_LIMINE_CONF[] =
"# Limine configuration for a single-kernel EasyOs project (default template of\n"
"# 'easyos build' for projects that still have main.c in the project root).\n"
"# Put your own limine.conf in the project folder to override this file.\n"
"\n"
"# Boot the only entry automatically after 0 seconds.\n"
"timeout: 0\n"
"\n"
"# Menu entry title (must start with '/').\n"
"/EasyOs\n"
"    # Use the Limine boot protocol.\n"
"    protocol: limine\n"
"\n"
"    # boot():/ is the volume containing this configuration file.\n"
"    path: boot():/boot/easyos.elf\n"
"\n"
"    # Passed to the kernel via LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID if requested.\n"
"    cmdline: console=framebuffer\n"
"\n"
"    # Preferred framebuffer mode; Limine falls back to a supported mode if\n"
"    # this exact resolution is unavailable. The console adapts automatically.\n"
"    resolution: 1280x800x32\n"
"\n"
"    # Boot files passed to easyos_install() as Limine modules. The string\n"
"    # after module_string tags the preceding module_path, so the kernel finds\n"
"    # every file by tag even if it was booted from a CD-ROM or an installed\n"
"    # disk. Installing from an installed disk uses these same files again.\n"
"    module_path: boot():/boot/easyos.elf\n"
"    module_string: easyos-kernel\n"
"    module_path: boot():/boot/limine/limine.conf\n"
"    module_string: limine-conf\n"
"    module_path: boot():/boot/limine/limine-bios.sys\n"
"    module_string: limine-bios-sys\n"
"    module_path: boot():/boot/limine/limine-bios.bin\n"
"    module_string: limine-bios-boot\n"
"    module_path: boot():/EFI/BOOT/BOOTX64.EFI\n"
"    module_string: uefi-loader\n"
"    # Data files packed from the project's files\\ folder; a kernel that\n"
"    # wants them copies them onto the disk's data partition with\n"
"    # easyos_install_files().\n"
"    module_path: boot():/boot/files.bin\n"
"    module_string: easyos-files\n";

/*
 * Default limine.conf for the split kernel\ + installer\ project: the ISO
 * boots the installer (build\installer.elf) and carries the kernel compiled
 * from kernel\ (build\easyos.elf) as the Limine module "easyos-kernel",
 * which the installer's 'install' command writes to the disk.
 */
static const char TEMPLATE_LIMINE_CONF_SPLIT[] =
"# Limine configuration for an EasyOs build ISO (default template of 'easyos build').\n"
"# The ISO boots the installer (installer\\main.c compiled to build\\installer.elf);\n"
"# the kernel compiled from kernel\\ is passed to it as the Limine module\n"
"# \"easyos-kernel\" and written to the disk by the installer's 'install' command.\n"
"# Put your own limine.conf in the project folder to override this file.\n"
"\n"
"# Boot the only entry automatically after 0 seconds.\n"
"timeout: 0\n"
"\n"
"# Menu entry title (must start with '/').\n"
"/EasyOs installer\n"
"    # Use the Limine boot protocol.\n"
"    protocol: limine\n"
"\n"
"    # boot():/ is the volume containing this configuration file.\n"
"    path: boot():/boot/installer.elf\n"
"\n"
"    # Passed to the installer via LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID if requested.\n"
"    cmdline: console=framebuffer\n"
"\n"
"    # Preferred framebuffer mode; Limine falls back to a supported mode if\n"
"    # this exact resolution is unavailable. The console adapts automatically.\n"
"    resolution: 1280x800x32\n"
"\n"
"    # Boot files passed to easyos_install() as Limine modules. The string\n"
"    # after module_string tags the preceding module_path, so the installer\n"
"    # finds every file by tag even if it was booted from a CD-ROM or an\n"
"    # installed disk. The kernel ELF below is what 'install' writes to the\n"
"    # disk as /boot/easyos.elf.\n"
"    module_path: boot():/boot/easyos.elf\n"
"    module_string: easyos-kernel\n"
"    module_path: boot():/boot/limine/limine.conf\n"
"    module_string: limine-conf\n"
"    module_path: boot():/boot/limine/limine-bios.sys\n"
"    module_string: limine-bios-sys\n"
"    module_path: boot():/boot/limine/limine-bios.bin\n"
"    module_string: limine-bios-boot\n"
"    module_path: boot():/EFI/BOOT/BOOTX64.EFI\n"
"    module_string: uefi-loader\n"
"    # Data files packed from the project's files\\ folder; the installer's\n"
"    # 'install' command copies them onto the disk's data partition\n"
"    # (easyos_install_files()).\n"
"    module_path: boot():/boot/files.bin\n"
"    module_string: easyos-files\n";

static const char TEMPLATE_VSCODE_SETTINGS[] =
"{\n"
"    // EasyOs SDK (installed by install.bat into %LOCALAPPDATA%\\EasyOs).\n"
"    \"C_Cpp.default.includePath\": [\n"
"        \"${env:LOCALAPPDATA}\\\\EasyOs\\\\include\"\n"
"    ],\n"
"    \"C_Cpp.default.cStandard\": \"c11\",\n"
"    \"files.trimTrailingWhitespace\": true,\n"
"    \"files.insertFinalNewline\": true\n"
"}\n";

static const char TEMPLATE_VSCODE_TASKS[] =
"{\n"
"    \"version\": \"2.0.0\",\n"
"    \"tasks\": [\n"
"        {\n"
"            \"label\": \"easyos: build\",\n"
"            \"type\": \"shell\",\n"
"            \"command\": \"easyos\",\n"
"            \"args\": [ \"build\" ],\n"
"            \"group\": { \"kind\": \"build\", \"isDefault\": true },\n"
"            \"problemMatcher\": []\n"
"        },\n"
"        {\n"
"            \"label\": \"easyos: run\",\n"
"            \"type\": \"shell\",\n"
"            \"command\": \"easyos\",\n"
"            \"args\": [ \"run\" ],\n"
"            \"group\": \"none\",\n"
"            \"problemMatcher\": []\n"
"        }\n"
"    ]\n"
"}\n";

/* -------------------------------------------------------------------------- */
/* Small helpers                                                                */
/* -------------------------------------------------------------------------- */

static bool iequals(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        char ca = (char)tolower((unsigned char)*a);
        char cb = (char)tolower((unsigned char)*b);
        if (ca != cb) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void join_path(char *out, size_t cap, const char *a, const char *b) {
    snprintf(out, cap, "%s\\%s", a, b);
}

static bool get_env(const char *name, char *out, size_t cap) {
    DWORD n = GetEnvironmentVariableA(name, out, (DWORD)cap);
    return n != 0 && n < cap;
}

static DWORD file_attrs(const char *path) {
    return GetFileAttributesA(path);
}

static bool file_exists(const char *path) {
    DWORD a = file_attrs(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool ensure_dir(const char *path) {
    if (CreateDirectoryA(path, NULL)) {
        return true;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        return true;
    }
    char parent[PATH_BUF];
    snprintf(parent, sizeof(parent), "%s", path);
    char *slash = strrchr(parent, '\\');
    if (slash == NULL) {
        return false;
    }
    *slash = '\0';
    if (!ensure_dir(parent)) {
        return false;
    }
    return CreateDirectoryA(path, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool copy_file(const char *src, const char *dst) {
    return CopyFileA(src, dst, FALSE) != 0;
}

static bool write_text_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    size_t len = strlen(text);
    bool ok = fwrite(text, 1, len, f) == len;
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

static bool remove_tree(const char *path) {
    DWORD attrs = file_attrs(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return true; /* nothing to do */
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        return DeleteFileA(path) != 0;
    }

    char pattern[PATH_BUF];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    bool ok = true;
    for (;;) {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
            /* skip */
        } else {
            char child[PATH_BUF];
            snprintf(child, sizeof(child), "%s\\%s", path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!remove_tree(child)) {
                    ok = false;
                }
            } else {
                SetFileAttributesA(child, FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileA(child) == 0) {
                    ok = false;
                }
            }
        }
        if (!FindNextFileA(h, &fd)) {
            if (GetLastError() != ERROR_NO_MORE_FILES) {
                ok = false;
            }
            break;
        }
    }
    FindClose(h);

    if (!RemoveDirectoryA(path)) {
        ok = false;
    }
    return ok;
}

static unsigned long long file_size(const char *path) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data)) {
        return 0;
    }
    ULARGE_INTEGER li;
    li.HighPart = data.nFileSizeHigh;
    li.LowPart = data.nFileSizeLow;
    return li.QuadPart;
}

static const char *file_name_of(const char *path) {
    const char *slash = strrchr(path, '\\');
    return (slash != NULL) ? slash + 1 : path;
}

/* Heap copy of a string (NULL on allocation failure). */
static char *dup_string(const char *text) {
    size_t len = strlen(text) + 1;
    char *copy = (char *)malloc(len);
    if (copy != NULL) {
        memcpy(copy, text, len);
    }
    return copy;
}

/* -------------------------------------------------------------------------- */
/* Process launching                                                            */
/* -------------------------------------------------------------------------- */

/*
 * Run a command line. With capture_output the child's stdout+stderr are
 * collected into out (truncated); otherwise the child shares this console.
 * 'hidden' adds CREATE_NO_WINDOW. Returns true when the process exits 0.
 */
static bool run_process(const char *cmdline, bool capture_output,
                        char *out, size_t out_cap, bool hidden) {
    size_t len = strlen(cmdline);
    char *cmd = (char *)malloc(len + 1);
    if (cmd == NULL) {
        return false;
    }
    memcpy(cmd, cmdline, len + 1);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE pipe_read = NULL;
    HANDLE pipe_write = NULL;
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);

    if (capture_output) {
        if (!CreatePipe(&pipe_read, &pipe_write, &sa, 0)) {
            free(cmd);
            return false;
        }
        SetHandleInformation(pipe_read, HANDLE_FLAG_INHERIT, 0);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = pipe_write;
        si.hStdError = pipe_write;
    }

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    DWORD flags = hidden ? CREATE_NO_WINDOW : 0;

    if (!CreateProcessA(NULL, cmd, NULL, NULL, capture_output,
                        flags, NULL, NULL, &si, &pi)) {
        DWORD err = GetLastError();
        fprintf(stderr, "[ERROR] Could not start: %s (error %lu)\n", cmdline,
                (unsigned long)err);
        if (pipe_read != NULL) CloseHandle(pipe_read);
        if (pipe_write != NULL) CloseHandle(pipe_write);
        free(cmd);
        return false;
    }

    if (pipe_write != NULL) {
        CloseHandle(pipe_write);
    }

    char captured[512];
    captured[0] = '\0';
    if (capture_output && pipe_read != NULL) {
        size_t total = 0;
        for (;;) {
            char chunk[512];
            DWORD got = 0;
            if (!ReadFile(pipe_read, chunk, sizeof(chunk), &got, NULL) || got == 0) {
                break;
            }
            if (total < sizeof(captured) - 1) {
                size_t room = sizeof(captured) - 1 - total;
                size_t n = got < room ? got : room;
                memcpy(captured + total, chunk, n);
                total += n;
            }
        }
        captured[total] = '\0';
        CloseHandle(pipe_read);
    }

    DWORD wait = WaitForSingleObject(pi.hProcess,
                                     capture_output ? 15000 : INFINITE);
    bool ok = false;
    DWORD exit_code = 1;
    if (wait == WAIT_OBJECT_0) {
        ok = GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code == 0;
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    free(cmd);

    if (capture_output && out != NULL && out_cap > 0) {
        snprintf(out, out_cap, "%s", captured);
    }
    return ok;
}

/* First line of "<exe> --version"; empty string when unavailable. */
static void tool_version(const char *exe, char *out, size_t cap) {
    out[0] = '\0';
    char cmd[CMD_BUF];
    snprintf(cmd, sizeof(cmd), "\"%s\" --version", exe);

    char buf[512];
    if (!run_process(cmd, true, buf, sizeof(buf), true)) {
        return;
    }
    char *nl = strchr(buf, '\n');
    if (nl != NULL) {
        *nl = '\0';
    }
    size_t l = strlen(buf);
    while (l > 0 && (buf[l - 1] == '\r' || buf[l - 1] == ' ' || buf[l - 1] == '\t')) {
        buf[--l] = '\0';
    }
    snprintf(out, cap, "%s", buf);
}

/* -------------------------------------------------------------------------- */
/* Tool location                                                                */
/* -------------------------------------------------------------------------- */

static bool find_in_path(const char *exe, char *out, size_t cap) {
    static char path_buf[32768];
    if (!get_env("PATH", path_buf, sizeof(path_buf))) {
        return false;
    }

    const char *p = path_buf;
    while (*p != '\0') {
        const char *semi = strchr(p, ';');
        size_t dir_len = (semi != NULL) ? (size_t)(semi - p) : strlen(p);
        if (dir_len > 0 && dir_len < PATH_BUF) {
            char dir[PATH_BUF];
            memcpy(dir, p, dir_len);
            dir[dir_len] = '\0';

            char *s = dir;
            while (*s == '"') {
                s++;
            }
            size_t l = strlen(s);
            while (l > 0 && (s[l - 1] == '"' || s[l - 1] == '\\' || s[l - 1] == '/')) {
                s[--l] = '\0';
            }
            if (l > 0) {
                char full[PATH_BUF];
                snprintf(full, sizeof(full), "%s\\%s", s, exe);
                if (file_exists(full)) {
                    snprintf(out, cap, "%s", full);
                    return true;
                }
            }
        }
        if (semi == NULL) {
            break;
        }
        p = semi + 1;
    }
    return false;
}

static bool find_tool(const char *exe, const char *const *fallback_dirs,
                      int fallback_count, char *out, size_t cap) {
    if (find_in_path(exe, out, cap)) {
        return true;
    }
    for (int i = 0; i < fallback_count; i++) {
        char full[PATH_BUF];
        snprintf(full, sizeof(full), "%s\\%s", fallback_dirs[i], exe);
        if (file_exists(full)) {
            snprintf(out, cap, "%s", full);
            return true;
        }
    }
    return false;
}

static bool setup_paths(void) {
    char local_appdata[PATH_BUF];
    if (!get_env("LOCALAPPDATA", local_appdata, sizeof(local_appdata))) {
        fprintf(stderr, "[ERROR] LOCALAPPDATA is not set; cannot locate the EasyOs SDK.\n");
        return false;
    }
    join_path(g_root, sizeof(g_root), local_appdata, "EasyOs");
    join_path(g_include, sizeof(g_include), g_root, "include");
    join_path(g_lib_a, sizeof(g_lib_a), g_root, "lib\\libeasyos.a");
    join_path(g_linker, sizeof(g_linker), g_root, "lib\\easyos\\linker.ld");
    join_path(g_limine_dir, sizeof(g_limine_dir), g_root, "third_party\\limine");
    return true;
}

/* Find clang/ld.lld/llvm-ar/xorriso/qemu the same way build.bat and run.bat do. */
static void locate_tools(char *qemu_out, size_t qemu_cap) {
    char program_files[PATH_BUF];
    bool have_pf = get_env("ProgramFiles", program_files, sizeof(program_files));

    char llvm_bin[PATH_BUF];
    if (have_pf) {
        join_path(llvm_bin, sizeof(llvm_bin), program_files, "LLVM\\bin");
    }
    const char *llvm_fallbacks[1] = { have_pf ? llvm_bin : "" };

    find_tool("clang.exe", llvm_fallbacks, 1, g_tools.clang, sizeof(g_tools.clang));
    find_tool("ld.lld.exe", llvm_fallbacks, 1, g_tools.lld, sizeof(g_tools.lld));
    find_tool("llvm-ar.exe", llvm_fallbacks, 1, g_tools.ar, sizeof(g_tools.ar));

    char cosmos_xorriso[PATH_BUF];
    char pf_xorriso[PATH_BUF];
    const char *xorriso_fallbacks[2];
    int xorriso_count = 0;
    if (get_env("LOCALAPPDATA", cosmos_xorriso, sizeof(cosmos_xorriso))) {
        join_path(cosmos_xorriso, sizeof(cosmos_xorriso), cosmos_xorriso,
                  "Cosmos\\Tools\\xorriso");
        xorriso_fallbacks[xorriso_count++] = cosmos_xorriso;
    }
    if (have_pf) {
        join_path(pf_xorriso, sizeof(pf_xorriso), program_files, "xorriso");
        xorriso_fallbacks[xorriso_count++] = pf_xorriso;
    }
    find_tool("xorriso.exe", xorriso_fallbacks, xorriso_count,
              g_tools.xorriso, sizeof(g_tools.xorriso));

    if (qemu_out != NULL && qemu_cap > 0) {
        qemu_out[0] = '\0';
        char qemu_dir[PATH_BUF];
        const char *qemu_fallbacks[1];
        int qemu_count = 0;
        if (have_pf) {
            join_path(qemu_dir, sizeof(qemu_dir), program_files, "qemu");
            qemu_fallbacks[qemu_count++] = qemu_dir;
        }
        find_tool("qemu-system-x86_64.exe", qemu_fallbacks, qemu_count,
                  qemu_out, qemu_cap);
    }
}

static bool limine_complete(void) {
    char path[PATH_BUF];
    for (int i = 0; i < LIMINE_FILE_COUNT; i++) {
        join_path(path, sizeof(path), g_limine_dir, LIMINE_FILES[i]);
        if (!file_exists(path)) {
            return false;
        }
    }
    return true;
}

static bool sdk_complete(void) {
    char headers[PATH_BUF];
    join_path(headers, sizeof(headers), g_include, "easyos\\easyos.h");
    return file_exists(g_lib_a) && file_exists(g_linker) &&
           file_exists(headers) && limine_complete();
}

/* -------------------------------------------------------------------------- */
/* doctor                                                                       */
/* -------------------------------------------------------------------------- */

static bool print_tool(const char *label, const char *path, const char *hint) {
    char version[512];
    if (path[0] != '\0' && file_exists(path)) {
        printf("  [OK]   %-10s %s\n", label, path);
        tool_version(path, version, sizeof(version));
        if (version[0] != '\0') {
            printf("         %s\n", version);
        }
        return true;
    }
    printf("  [MISS] %-10s not found\n", label);
    if (hint != NULL) {
        printf("         %s\n", hint);
    }
    return false;
}

static bool print_check(const char *label, const char *path, bool ok,
                        const char *hint) {
    if (ok) {
        printf("  [OK]   %-16s %s\n", label, path);
    } else {
        printf("  [MISS] %-16s not found\n", label);
        if (hint != NULL) {
            printf("         %s\n", hint);
        }
    }
    return ok;
}

static int cmd_doctor(void) {
    int problems = 0;

    printf("easyOs %s - doctor\n", EASYOS_VERSION);
    printf("============================================================\n");
    printf("Toolchain:\n");

    char qemu[PATH_BUF];
    locate_tools(qemu, sizeof(qemu));

    if (!print_tool("clang", g_tools.clang,
                    "Install LLVM (https://llvm.org/) or add clang.exe to PATH\n"
                    "         (also checked: %ProgramFiles%\\LLVM\\bin\\clang.exe).")) {
        problems++;
    }
    if (!print_tool("ld.lld", g_tools.lld,
                    "It ships with LLVM and is usually next to clang.exe.")) {
        problems++;
    }
    if (!print_tool("llvm-ar", g_tools.ar,
                    "It ships with LLVM and is usually next to clang.exe.")) {
        problems++;
    }
    if (!print_tool("xorriso", g_tools.xorriso,
                    "Add xorriso.exe to PATH, install it under %ProgramFiles%\\xorriso,\n"
                    "         or place it at %LOCALAPPDATA%\\Cosmos\\Tools\\xorriso\\xorriso.exe.")) {
        problems++;
    }
    if (!print_tool("qemu", qemu,
                    "Install QEMU or add qemu-system-x86_64.exe to PATH\n"
                    "         (also checked: %ProgramFiles%\\qemu; needed for 'easyos run').")) {
        problems++;
    }

    printf("\nEasyOs SDK (%s):\n", g_root);
    const char *hint_install =
        "Run install.bat from the EasyOs repository to install it.";

    if (!print_check("library", g_lib_a, file_exists(g_lib_a), hint_install)) {
        problems++;
    }
    if (!print_check("linker script", g_linker, file_exists(g_linker), hint_install)) {
        problems++;
    }

    char headers[PATH_BUF];
    join_path(headers, sizeof(headers), g_include, "easyos\\easyos.h");
    if (!print_check("headers", headers, file_exists(headers), hint_install)) {
        problems++;
    }

    char limine_path[PATH_BUF];
    for (int i = 0; i < LIMINE_FILE_COUNT; i++) {
        join_path(limine_path, sizeof(limine_path), g_limine_dir, LIMINE_FILES[i]);
        bool ok = file_exists(limine_path);
        if (!ok) {
            problems++;
        }
        printf("  [%s] Limine %-14s %s\n", ok ? "OK  " : "MISS", LIMINE_FILES[i],
               ok ? "" : hint_install);
    }

    printf("\n============================================================\n");
    if (problems == 0) {
        printf(" [OK] Everything is ready.\n");
        printf("      Create a project:  easyos init mykernel\n");
        return 0;
    }
    printf(" [FAIL] %d problem(s) found - see the messages above.\n", problems);
    return 1;
}

/* -------------------------------------------------------------------------- */
/* init                                                                         */
/* -------------------------------------------------------------------------- */

static int cmd_init(int argc, char **argv) {
    const char *target = (argc >= 3) ? argv[2] : ".";

    char dir[PATH_BUF];
    DWORD n = GetFullPathNameA(target, PATH_BUF, dir, NULL);
    if (n == 0 || n >= PATH_BUF) {
        fprintf(stderr, "[ERROR] Invalid folder name: %s\n", target);
        return 1;
    }

    DWORD attrs = file_attrs(dir);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        fprintf(stderr, "[ERROR] '%s' exists but is not a folder.\n", target);
        return 1;
    }
    if (!ensure_dir(dir)) {
        fprintf(stderr, "[ERROR] Could not create the folder '%s'.\n", dir);
        return 1;
    }

    /* The two code folders: kernel\ (the OS) and installer\ (format + install). */
    char kernel_dir[PATH_BUF];
    char installer_dir[PATH_BUF];
    join_path(kernel_dir, sizeof(kernel_dir), dir, "kernel");
    join_path(installer_dir, sizeof(installer_dir), dir, "installer");
    if (!ensure_dir(kernel_dir)) {
        fprintf(stderr, "[ERROR] Could not create %s\n", kernel_dir);
        return 1;
    }
    if (!ensure_dir(installer_dir)) {
        fprintf(stderr, "[ERROR] Could not create %s\n", installer_dir);
        return 1;
    }

    char kernel_main[PATH_BUF];
    char installer_main[PATH_BUF];
    join_path(kernel_main, sizeof(kernel_main), kernel_dir, "main.c");
    join_path(installer_main, sizeof(installer_main), installer_dir, "main.c");
    if (file_exists(kernel_main) || file_exists(installer_main)) {
        fprintf(stderr, "[ERROR] kernel\\main.c or installer\\main.c already exists\n");
        fprintf(stderr, "        in '%s'.\n", dir);
        fprintf(stderr, "        'easyos init' refuses to overwrite existing code;\n");
        fprintf(stderr, "        choose an empty folder instead.\n");
        return 1;
    }

    if (!write_text_file(kernel_main, TEMPLATE_KERNEL_MAIN_C)) {
        fprintf(stderr, "[ERROR] Could not write %s\n", kernel_main);
        return 1;
    }
    if (!write_text_file(installer_main, TEMPLATE_INSTALLER_MAIN_C)) {
        fprintf(stderr, "[ERROR] Could not write %s\n", installer_main);
        return 1;
    }

    /* files\: arbitrary data files that 'install' copies onto the disk.
     * An existing files\ folder is the user's data - never touched. */
    char files_dir[PATH_BUF];
    join_path(files_dir, sizeof(files_dir), dir, "files");
    DWORD files_attrs = file_attrs(files_dir);
    bool had_files = files_attrs != INVALID_FILE_ATTRIBUTES &&
                     (files_attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (!ensure_dir(files_dir)) {
        fprintf(stderr, "[ERROR] Could not create %s\n", files_dir);
        return 1;
    }
    if (!had_files) {
        char welcome[PATH_BUF];
        join_path(welcome, sizeof(welcome), files_dir, "welcome.txt");
        if (!write_text_file(welcome, TEMPLATE_FILES_WELCOME)) {
            fprintf(stderr, "[ERROR] Could not write %s\n", welcome);
            return 1;
        }
    }

    char vscode[PATH_BUF];
    join_path(vscode, sizeof(vscode), dir, ".vscode");
    if (!ensure_dir(vscode)) {
        fprintf(stderr, "[ERROR] Could not create %s\n", vscode);
        return 1;
    }

    char settings[PATH_BUF];
    join_path(settings, sizeof(settings), vscode, "settings.json");
    bool wrote_settings = false;
    if (!file_exists(settings)) {
        wrote_settings = write_text_file(settings, TEMPLATE_VSCODE_SETTINGS);
    }
    char tasks[PATH_BUF];
    join_path(tasks, sizeof(tasks), vscode, "tasks.json");
    bool wrote_tasks = false;
    if (!file_exists(tasks)) {
        wrote_tasks = write_text_file(tasks, TEMPLATE_VSCODE_TASKS);
    }

    /* Old-layout hint: a root main.c would be ignored by the split build. */
    char root_main[PATH_BUF];
    join_path(root_main, sizeof(root_main), dir, "main.c");
    if (file_exists(root_main)) {
        printf("[WARN] main.c exists in the project root (old layout); the new\n");
        printf("       'easyos build' uses kernel\\ + installer\\ and ignores it.\n");
    }

    printf("[OK] Project created in %s\n", dir);
    printf("  kernel\\main.c          the kernel source (examples/minimal style)\n");
    printf("  installer\\main.c       the installer: 'format' + 'install' commands\n");
    if (had_files) {
        printf("  files\\                  kept - your data files are untouched\n");
    } else {
        printf("  files\\welcome.txt       data files copied onto the disk by 'install'\n");
        printf("                          (add your own files here, folders allowed)\n");
    }
    if (wrote_settings) {
        printf("  .vscode\\settings.json  editor settings (EasyOs include path)\n");
    } else {
        printf("  .vscode\\settings.json  already existed - kept\n");
    }
    if (wrote_tasks) {
        printf("  .vscode\\tasks.json     build/run tasks (Ctrl+Shift+B = easyos build)\n");
    } else {
        printf("  .vscode\\tasks.json     already existed - kept\n");
    }
    printf("\nNext steps:\n");
    printf("  cd %s        (or open the folder in VS Code)\n", dir);
    printf("  easyos build            compile kernel\\ + installer\\ -> build\\easyos.iso\n");
    printf("  easyos run disk         boot the ISO with a disk image (disk.img) attached,\n");
    printf("                          then type 'format' and 'install' in the installer\n");
    printf("  easyos run bootdisk     boot the installed disk (no ISO)\n");
    return 0;
}

/* -------------------------------------------------------------------------- */
/* build                                                                        */
/* -------------------------------------------------------------------------- */

/* Port of tools\mkboot.c: run limine.exe bios-install on a scratch image and
 * extract the BIOS boot blob (440 MBR bytes + stage 2 at 0x1000). */
#define TEMP_IMAGE_BYTES (2u * 1024u * 1024u)
#define MBR_CODE_BYTES   440u
#define STAGE_OFFSET     0x1000u
#define STAGE_SIZE       0x6517u
#define BLOB_SIZE        (STAGE_OFFSET + STAGE_SIZE)

static bool create_zero_image(const char *path) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return false;
    }
    unsigned char zeros[4096];
    memset(zeros, 0, sizeof(zeros));
    size_t remaining = TEMP_IMAGE_BYTES;
    bool ok = true;
    while (remaining > 0) {
        size_t chunk = remaining < sizeof(zeros) ? remaining : sizeof(zeros);
        if (fwrite(zeros, 1, chunk, file) != chunk) {
            ok = false;
            break;
        }
        remaining -= chunk;
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    return ok;
}

static bool make_limine_bios_blob(const char *limine_exe, const char *temp_image,
                                  const char *output) {
    if (!create_zero_image(temp_image)) {
        fprintf(stderr, "[ERROR] Could not create temporary image %s.\n", temp_image);
        return false;
    }

    char cmd[CMD_BUF];
    snprintf(cmd, sizeof(cmd), "\"%s\" bios-install \"%s\" --force --quiet",
             limine_exe, temp_image);
    if (!run_process(cmd, false, NULL, 0, true)) {
        fprintf(stderr, "[ERROR] limine.exe bios-install failed.\n");
        (void)remove(temp_image);
        return false;
    }

    FILE *input = fopen(temp_image, "rb");
    if (input == NULL) {
        fprintf(stderr, "[ERROR] Could not open temporary image %s.\n", temp_image);
        (void)remove(temp_image);
        return false;
    }
    uint8_t *image = (uint8_t *)malloc(TEMP_IMAGE_BYTES);
    if (image == NULL) {
        fclose(input);
        fprintf(stderr, "[ERROR] Out of memory.\n");
        (void)remove(temp_image);
        return false;
    }
    size_t got = fread(image, 1, TEMP_IMAGE_BYTES, input);
    fclose(input);
    (void)remove(temp_image);
    if (got != TEMP_IMAGE_BYTES) {
        free(image);
        fprintf(stderr, "[ERROR] Temporary image is incomplete.\n");
        return false;
    }

    if (image[STAGE_OFFSET] == 0 && image[STAGE_OFFSET + 1u] == 0) {
        free(image);
        fprintf(stderr, "[ERROR] limine.exe did not install the BIOS stage 2.\n");
        return false;
    }
    for (size_t i = BLOB_SIZE; i < TEMP_IMAGE_BYTES; i++) {
        if (image[i] != 0) {
            free(image);
            fprintf(stderr,
                    "[ERROR] Limine BIOS stage 2 is larger than expected; "
                    "update STAGE_SIZE in tools\\easyos.c.\n");
            return false;
        }
    }

    uint8_t *blob = (uint8_t *)calloc(BLOB_SIZE, 1);
    if (blob == NULL) {
        free(image);
        fprintf(stderr, "[ERROR] Out of memory.\n");
        return false;
    }
    memcpy(blob, image, MBR_CODE_BYTES);
    memcpy(blob + STAGE_OFFSET, image + STAGE_OFFSET, STAGE_SIZE);
    free(image);

    FILE *out = fopen(output, "wb");
    if (out == NULL) {
        free(blob);
        fprintf(stderr, "[ERROR] Could not create %s.\n", output);
        return false;
    }
    bool ok = fwrite(blob, 1, BLOB_SIZE, out) == BLOB_SIZE;
    if (fclose(out) != 0) {
        ok = false;
    }
    free(blob);
    if (!ok) {
        fprintf(stderr, "[ERROR] Could not write %s.\n", output);
        return false;
    }
    return true;
}

/* -------------------------------------------------------------------------- */
/* Multi-file compilation for the split kernel\ + installer\ project           */
/* -------------------------------------------------------------------------- */

/* "src\foo.c" -> "obj\foo.obj"; false when the result does not fit. */
static bool obj_path_from_c(const char *source, char *out, size_t cap) {
    size_t len = strlen(source);
    if (len + 5 > cap) {
        return false;
    }
    memcpy(out, source, len + 1);
    if (len >= 2 && out[len - 2] == '.' && out[len - 1] == 'c') {
        out[len - 1] = 'o';          /* ".co" + "bj" + NUL */
        memcpy(out + len, "bj", 3);
    } else {
        memcpy(out + len, ".obj", 5);
    }
    return true;
}

static bool compile_c_file(const char *source, const char *object) {
    char cmd[CMD_BUF];
    snprintf(cmd, sizeof(cmd),
             "\"%s\" -target x86_64-unknown-none-elf -std=c11 -O2 -g "
             "-ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie "
             "-fno-common -fno-asynchronous-unwind-tables -fno-unwind-tables -m64 "
             "-march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone "
             "-mcmodel=kernel -ffunction-sections -fdata-sections -Wall -Wextra "
             "-Werror -I\"%s\" -I\"%s\" -c \"%s\" -o \"%s\"",
             g_tools.clang, g_include, g_limine_dir, source, object);
    return run_process(cmd, false, NULL, 0, false);
}

static void free_string_list(char **list, int count) {
    if (list == NULL) {
        return;
    }
    for (int i = 0; i < count; i++) {
        free(list[i]);
    }
    free(list);
}

/*
 * Compile every *.c file directly inside src_dir (top level only) into
 * obj_dir\<name>.obj and collect the object paths. On success *out_objects
 * receives a heap array of *out_count paths (free them with
 * free_string_list); false when a source fails or no sources were found.
 */
static bool compile_folder(const char *src_dir, const char *obj_dir,
                           char ***out_objects, int *out_count) {
    *out_objects = NULL;
    *out_count = 0;

    if (!ensure_dir(obj_dir)) {
        fprintf(stderr, "[ERROR] Could not create %s\n", obj_dir);
        return false;
    }

    char pattern[PATH_BUF];
    join_path(pattern, sizeof(pattern), src_dir, "*.c");
    WIN32_FIND_DATAA fd;
    HANDLE handle = FindFirstFileA(pattern, &fd);
    if (handle == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "[ERROR] No .c files found in %s\n", src_dir);
        return false;
    }

    char **objects = NULL;
    int count = 0;
    bool ok = true;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        char source[PATH_BUF];
        join_path(source, sizeof(source), src_dir, fd.cFileName);

        char object[PATH_BUF];
        if (!obj_path_from_c(source, object, sizeof(object))) {
            fprintf(stderr, "[ERROR] Path too long: %s\n", source);
            ok = false;
            break;
        }
        if (!compile_c_file(source, object)) {
            fprintf(stderr, "[ERROR] Compilation failed: %s\n", source);
            ok = false;
            break;
        }

        char **grown = (char **)realloc(objects, (size_t)(count + 1) * sizeof(char *));
        if (grown == NULL) {
            fprintf(stderr, "[ERROR] Out of memory.\n");
            ok = false;
            break;
        }
        objects = grown;
        objects[count] = dup_string(object);
        if (objects[count] == NULL) {
            fprintf(stderr, "[ERROR] Out of memory.\n");
            ok = false;
            break;
        }
        count++;
    } while (FindNextFileA(handle, &fd));

    if (GetLastError() != ERROR_NO_MORE_FILES) {
        ok = false;
    }
    FindClose(handle);

    if (!ok || count == 0) {
        free_string_list(objects, count);
        return false;
    }
    *out_objects = objects;
    *out_count = count;
    return true;
}

/* Link the given objects plus the EasyOs library into one kernel ELF. */
static bool link_elf(char **objects, int object_count, const char *out_elf) {
    size_t total = 1024;
    for (int i = 0; i < object_count; i++) {
        total += strlen(objects[i]) + 8;
    }
    char *cmd = (char *)malloc(total);
    if (cmd == NULL) {
        fprintf(stderr, "[ERROR] Out of memory.\n");
        return false;
    }

    int written = snprintf(cmd, total,
                           "\"%s\" -m elf_x86_64 -nostdlib -static "
                           "-z max-page-size=0x1000 -z noexecstack --gc-sections "
                           "-T \"%s\" -o \"%s\"",
                           g_tools.lld, g_linker, out_elf);
    if (written < 0 || (size_t)written >= total) {
        free(cmd);
        return false;
    }
    size_t pos = (size_t)written;
    for (int i = 0; i < object_count; i++) {
        pos += (size_t)snprintf(cmd + pos, total - pos, " \"%s\"", objects[i]);
    }
    snprintf(cmd + pos, total - pos, " \"%s\"", g_lib_a);

    bool ok = run_process(cmd, false, NULL, 0, false);
    free(cmd);
    return ok;
}

static bool dir_exists(const char *path) {
    DWORD attrs = file_attrs(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/* True when the project uses the split kernel\ + installer\ layout. */
static bool project_has_split_layout(void) {
    return dir_exists("kernel") || dir_exists("installer");
}

/* -------------------------------------------------------------------------- */
/* Packing the project's files\ folder into the build ISO                      */
/* -------------------------------------------------------------------------- */

/*
 * 'easyos build' packs every file under the project's files\ folder into
 * build\files.bin; make_iso() carries it as boot\files.bin and the default
 * limine.conf templates pass it to the booted program as the Limine module
 * "easyos-files". The installer's 'install' command copies the files onto
 * the disk's data partition with easyos_install_files()
 * (lib/easyos/install.c).
 *
 * Manifest layout written here (parsed by easyos_install_files):
 *
 *   EASYOS-FILES 1\n
 *   <file count>\n
 *   then, per file:  <byte size>\n<relative path>\n<raw bytes>
 *
 * Paths are relative to files\ and use '/' separators; the guest writes
 * them at the volume root, recreating the folder structure. The 254-byte
 * limit is FS_MAX_PATH - 2 in the EasyOs headers ('/' + path + NUL).
 */
#define DATA_PATH_MAX 254

/* Recursively collect every regular file under abs_dir into *out_paths as
 * heap strings, each holding the file's path relative to the files\ folder
 * with '/' separators. Missing or empty folders collect nothing. */
static bool collect_data_files(const char *abs_dir, const char *rel_dir,
                               char ***out_paths, size_t *out_count,
                               size_t *out_cap) {
    char pattern[PATH_BUF];
    join_path(pattern, sizeof(pattern), abs_dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE handle = FindFirstFileA(pattern, &fd);
    if (handle == INVALID_HANDLE_VALUE) {
        return true; /* missing or empty folder: nothing to collect */
    }

    bool ok = true;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) {
            continue;
        }
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
                                   FILE_ATTRIBUTE_REPARSE_POINT)) {
            continue;
        }

        char child_rel[PATH_BUF];
        int written = (rel_dir[0] == '\0')
            ? snprintf(child_rel, sizeof(child_rel), "%s", fd.cFileName)
            : snprintf(child_rel, sizeof(child_rel), "%s/%s", rel_dir, fd.cFileName);
        if (written < 0 || (size_t)written >= sizeof(child_rel) ||
            strlen(child_rel) > DATA_PATH_MAX) {
            fprintf(stderr, "[ERROR] Path too long for the files\\ folder: %s\\%s\n",
                    rel_dir[0] ? rel_dir : "files", fd.cFileName);
            ok = false;
            break;
        }

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char child_abs[PATH_BUF];
            join_path(child_abs, sizeof(child_abs), abs_dir, fd.cFileName);
            if (!collect_data_files(child_abs, child_rel, out_paths,
                                    out_count, out_cap)) {
                ok = false;
                break;
            }
            continue;
        }

        char **grown = (char **)realloc(*out_paths,
                                        (*out_cap + 1) * sizeof(char *));
        if (grown == NULL) {
            fprintf(stderr, "[ERROR] Out of memory.\n");
            ok = false;
            break;
        }
        *out_paths = grown;
        (*out_paths)[*out_count] = dup_string(child_rel);
        if ((*out_paths)[*out_count] == NULL) {
            fprintf(stderr, "[ERROR] Out of memory.\n");
            ok = false;
            break;
        }
        (*out_count)++;
        (*out_cap)++;
    } while (FindNextFileA(handle, &fd));

    if (GetLastError() != ERROR_NO_MORE_FILES) {
        ok = false;
    }
    FindClose(handle);
    return ok;
}

/*
 * Pack every file under files_dir into out_blob (the "easyos-files"
 * manifest described above). *out_count receives the number of files
 * packed; an empty or missing files_dir yields a valid empty manifest.
 * Returns false on I/O errors.
 */
static bool pack_files_folder(const char *files_dir, const char *out_blob,
                              size_t *out_count) {
    *out_count = 0;
    char **paths = NULL;
    size_t count = 0, cap = 0;
    bool ok = collect_data_files(files_dir, "", &paths, &count, &cap);

    FILE *out = NULL;
    if (ok) {
        out = fopen(out_blob, "wb");
        if (out == NULL) {
            fprintf(stderr, "[ERROR] Could not create %s\n", out_blob);
            ok = false;
        }
    }

    char header[64];
    int header_length = 0;
    if (ok) {
        header_length = snprintf(header, sizeof(header),
                                 "EASYOS-FILES 1\n%llu\n",
                                 (unsigned long long)count);
        ok = header_length > 0 && (size_t)header_length < sizeof(header) &&
             fwrite(header, 1, (size_t)header_length, out) == (size_t)header_length;
    }

    unsigned char buffer[64 * 1024];
    for (size_t i = 0; ok && i < count; i++) {
        /* paths[] holds '/'-separated relative paths; open with '\'. */
        char abs[PATH_BUF];
        join_path(abs, sizeof(abs), files_dir, paths[i]);
        for (char *p = abs; *p != '\0'; p++) {
            if (*p == '/') {
                *p = '\\';
            }
        }

        unsigned long long size = file_size(abs);
        char size_line[32];
        int size_length = snprintf(size_line, sizeof(size_line), "%llu\n", size);
        size_t path_length = strlen(paths[i]);
        ok = size_length > 0 && (size_t)size_length < sizeof(size_line) &&
             fwrite(size_line, 1, (size_t)size_length, out) == (size_t)size_length &&
             fwrite(paths[i], 1, path_length, out) == path_length &&
             fputc('\n', out) != EOF;

        if (ok && size > 0) {
            FILE *in = fopen(abs, "rb");
            if (in == NULL) {
                fprintf(stderr, "[ERROR] Could not open %s for packing\n", paths[i]);
                ok = false;
            } else {
                size_t remaining = (size_t)size;
                while (ok && remaining > 0) {
                    size_t chunk = remaining < sizeof(buffer) ? remaining
                                                              : sizeof(buffer);
                    size_t got = fread(buffer, 1, chunk, in);
                    if (got == 0) {
                        fprintf(stderr, "[ERROR] Could not read %s for packing\n",
                                paths[i]);
                        ok = false;
                        break;
                    }
                    if (fwrite(buffer, 1, got, out) != got) {
                        fprintf(stderr, "[ERROR] Could not write %s\n", out_blob);
                        ok = false;
                        break;
                    }
                    remaining -= got;
                }
                fclose(in);
            }
        }
        if (!ok) {
            fprintf(stderr, "[ERROR] Failed while packing %s\n", paths[i]);
        }
    }

    if (out != NULL && fclose(out) != 0) {
        ok = false;
    }
    for (size_t i = 0; i < count; i++) {
        free(paths[i]);
    }
    free(paths);

    if (ok) {
        *out_count = count;
    }
    return ok;
}

/* Port of build.bat's :make_iso: hybrid BIOS + UEFI ISO with Limine.
 *
 * boot_elf is the ELF Limine boots; it is copied to boot\<boot_name> on the
 * ISO. When kernel_elf differs from boot_elf it is also copied to
 * boot\easyos.elf, so the limine.conf module lines can hand it to the
 * booted program as the "easyos-kernel" module (the split layout boots the
 * installer and passes it the kernel). conf_default is written when the
 * project has no limine.conf of its own. */
static bool make_iso(const char *boot_elf, const char *boot_name,
                     const char *kernel_elf, const char *conf_default,
                     const char *output_iso, const char *limine_exe) {
    const char *stage = "build\\iso_easyos";
    if (!remove_tree(stage)) {
        fprintf(stderr, "[ERROR] Could not clean %s\n", stage);
        return false;
    }

    char dir[PATH_BUF];
    join_path(dir, sizeof(dir), stage, "boot\\limine");
    if (!ensure_dir(dir)) {
        fprintf(stderr, "[ERROR] Could not create %s\n", dir);
        return false;
    }
    join_path(dir, sizeof(dir), stage, "EFI\\BOOT");
    if (!ensure_dir(dir)) {
        fprintf(stderr, "[ERROR] Could not create %s\n", dir);
        return false;
    }

    /* limine.conf: the project's own file when present, else the default. */
    char conf_dst[PATH_BUF];
    join_path(conf_dst, sizeof(conf_dst), stage, "boot\\limine\\limine.conf");
    if (file_exists("limine.conf")) {
        if (!copy_file("limine.conf", conf_dst)) {
            fprintf(stderr, "[ERROR] Could not copy limine.conf into the ISO.\n");
            return false;
        }
    } else if (!write_text_file(conf_dst, conf_default)) {
        fprintf(stderr, "[ERROR] Could not write the default limine.conf.\n");
        return false;
    }

    char src[PATH_BUF], dst[PATH_BUF];
    static const char *cd_files[] = {
        "limine-bios.sys", "limine-bios-cd.bin", "limine-uefi-cd.bin",
    };
    char boot_limine[PATH_BUF];
    join_path(boot_limine, sizeof(boot_limine), stage, "boot\\limine");
    for (int i = 0; i < 3; i++) {
        join_path(src, sizeof(src), g_limine_dir, cd_files[i]);
        join_path(dst, sizeof(dst), boot_limine, cd_files[i]);
        if (!copy_file(src, dst)) {
            fprintf(stderr, "[ERROR] Could not copy %s into the ISO.\n", src);
            return false;
        }
    }

    join_path(src, sizeof(src), g_limine_dir, "BOOTX64.EFI");
    join_path(dst, sizeof(dst), stage, "EFI\\BOOT\\BOOTX64.EFI");
    if (!copy_file(src, dst)) {
        fprintf(stderr, "[ERROR] Could not copy BOOTX64.EFI into the ISO.\n");
        return false;
    }

    join_path(src, sizeof(src), "build", "limine-bios.bin");
    join_path(dst, sizeof(dst), boot_limine, "limine-bios.bin");
    if (!copy_file(src, dst)) {
        fprintf(stderr, "[ERROR] Could not copy build\\limine-bios.bin into the ISO.\n");
        return false;
    }

    /* The ELF Limine boots (the installer in the split layout). */
    char boot_dst[PATH_BUF];
    snprintf(boot_dst, sizeof(boot_dst), "boot\\%s", boot_name);
    join_path(dst, sizeof(dst), stage, boot_dst);
    if (!copy_file(boot_elf, dst)) {
        fprintf(stderr, "[ERROR] Could not copy %s into the ISO.\n", boot_elf);
        return false;
    }

    /* The split layout also carries the kernel as the "easyos-kernel"
     * module; the single-kernel layout boots and installs the same ELF. */
    if (kernel_elf != NULL && strcmp(kernel_elf, boot_elf) != 0) {
        join_path(dst, sizeof(dst), stage, "boot\\easyos.elf");
        if (!copy_file(kernel_elf, dst)) {
            fprintf(stderr, "[ERROR] Could not copy the kernel into the ISO.\n");
            return false;
        }
    }

    /* Data files packed from the project's files\ folder (the build always
     * packs one, even an empty manifest); the installer's 'install' command
     * copies them onto the disk's data partition via easyos_install_files(). */
    if (file_exists("build\\files.bin")) {
        join_path(dst, sizeof(dst), stage, "boot\\files.bin");
        if (!copy_file("build\\files.bin", dst)) {
            fprintf(stderr, "[ERROR] Could not copy build\\files.bin into the ISO.\n");
            return false;
        }
    }

    char cmd[CMD_BUF];
    snprintf(cmd, sizeof(cmd),
             "\"%s\" -as mkisofs -R -r -J -b boot/limine/limine-bios-cd.bin "
             "-no-emul-boot -boot-load-size 4 -boot-info-table -hfsplus "
             "-apm-block-size 2048 --efi-boot boot/limine/limine-uefi-cd.bin "
             "-efi-boot-part --efi-boot-image --protective-msdos-label \"%s\" "
             "-o \"%s\"",
             g_tools.xorriso, stage, output_iso);
    if (!run_process(cmd, false, NULL, 0, false)) {
        fprintf(stderr, "[ERROR] xorriso failed to create %s\n", output_iso);
        return false;
    }

    printf("Installing the Limine BIOS boot code into %s...\n", output_iso);
    snprintf(cmd, sizeof(cmd), "\"%s\" bios-install \"%s\"", limine_exe, output_iso);
    if (!run_process(cmd, false, NULL, 0, false)) {
        fprintf(stderr, "[ERROR] limine.exe bios-install failed.\n");
        return false;
    }
    return true;
}

static void print_output(const char *path) {
    char full[PATH_BUF];
    DWORD n = GetFullPathNameA(path, PATH_BUF, full, NULL);
    const char *shown = (n > 0 && n < PATH_BUF) ? full : path;
    printf("  %-14s : %s [%llu bytes]\n", file_name_of(path), shown,
           file_size(path));
}

static bool check_build_inputs(void) {
    locate_tools(NULL, 0);
    if (g_tools.clang[0] == '\0' || g_tools.lld[0] == '\0' ||
        g_tools.ar[0] == '\0' || g_tools.xorriso[0] == '\0') {
        fprintf(stderr, "[ERROR] Required tools are missing. Run 'easyos doctor' for details.\n");
        return false;
    }

    if (!sdk_complete()) {
        fprintf(stderr, "[ERROR] The EasyOs SDK is incomplete in %s\n", g_root);
        fprintf(stderr, "        Run install.bat from the EasyOs repository, then 'easyos doctor'.\n");
        return false;
    }
    return true;
}

/* Old single-file layout: main.c in the project root installs itself. */
static int build_single_project(void) {
    char limine_exe[PATH_BUF];
    join_path(limine_exe, sizeof(limine_exe), g_limine_dir, "limine.exe");

    printf("[1/5] Compiling main.c...\n");
    if (!compile_c_file("main.c", "build\\main.obj")) {
        fprintf(stderr, "[ERROR] C compilation failed.\n");
        return 1;
    }

    printf("[2/5] Linking build\\easyos.elf...\n");
    char *objects[] = { "build\\main.obj" };
    if (!link_elf(objects, 1, "build\\easyos.elf") ||
        !file_exists("build\\easyos.elf")) {
        fprintf(stderr, "[ERROR] Linking failed.\n");
        return 1;
    }

    printf("[3/5] Packing files\\ -> build\\files.bin...\n");
    size_t file_count = 0;
    if (!pack_files_folder("files", "build\\files.bin", &file_count)) {
        fprintf(stderr, "[ERROR] Packing the files\\ folder failed.\n");
        return 1;
    }
    if (file_count == 0) {
        printf("      (no data files - an empty manifest is carried)\n");
    } else {
        printf("      %llu data file(s) will be installed onto the disk.\n",
               (unsigned long long)file_count);
    }

    printf("[4/5] Generating build\\limine-bios.bin...\n");
    if (!make_limine_bios_blob(limine_exe, "build\\limine-temp.img",
                               "build\\limine-bios.bin")) {
        return 1;
    }

    printf("[5/5] Creating build\\easyos.iso with Limine (BIOS + UEFI)...\n");
    if (!make_iso("build\\easyos.elf", "easyos.elf", NULL, TEMPLATE_LIMINE_CONF,
                  "build\\easyos.iso", limine_exe)) {
        return 1;
    }

    printf("\n============================================================\n");
    printf(" [OK] Build finished successfully.\n");
    print_output("build\\easyos.elf");
    print_output("build\\easyos.iso");
    printf("============================================================\n");
    printf(" Run it:  easyos run\n");
    return 0;
}

/*
 * Split layout: the ISO boots the installer (build\installer.elf) and
 * carries the kernel compiled from kernel\ (build\easyos.elf) as the Limine
 * module "easyos-kernel"; the installer's 'install' command writes that
 * kernel to the disk.
 */
static int build_split_project(void) {
    char limine_exe[PATH_BUF];
    join_path(limine_exe, sizeof(limine_exe), g_limine_dir, "limine.exe");

    char **kernel_objects = NULL;
    int kernel_count = 0;
    char **installer_objects = NULL;
    int installer_count = 0;
    int result = 1;

    printf("[1/7] Compiling kernel\\*.c...\n");
    if (!compile_folder("kernel", "build\\kernel", &kernel_objects,
                        &kernel_count)) {
        goto done;
    }

    printf("[2/7] Linking build\\easyos.elf (the kernel)...\n");
    if (!link_elf(kernel_objects, kernel_count, "build\\easyos.elf") ||
        !file_exists("build\\easyos.elf")) {
        fprintf(stderr, "[ERROR] Linking the kernel failed.\n");
        goto done;
    }

    printf("[3/7] Compiling installer\\*.c...\n");
    if (!compile_folder("installer", "build\\installer", &installer_objects,
                        &installer_count)) {
        goto done;
    }

    printf("[4/7] Linking build\\installer.elf (the installer)...\n");
    if (!link_elf(installer_objects, installer_count, "build\\installer.elf") ||
        !file_exists("build\\installer.elf")) {
        fprintf(stderr, "[ERROR] Linking the installer failed.\n");
        goto done;
    }

    printf("[5/7] Packing files\\ -> build\\files.bin...\n");
    {
        size_t file_count = 0;
        if (!pack_files_folder("files", "build\\files.bin", &file_count)) {
            fprintf(stderr, "[ERROR] Packing the files\\ folder failed.\n");
            goto done;
        }
        if (file_count == 0) {
            printf("      (no data files - an empty manifest is carried)\n");
        } else {
            printf("      %llu data file(s) will be installed onto the disk.\n",
                   (unsigned long long)file_count);
        }
    }

    printf("[6/7] Generating build\\limine-bios.bin...\n");
    if (!make_limine_bios_blob(limine_exe, "build\\limine-temp.img",
                               "build\\limine-bios.bin")) {
        goto done;
    }

    printf("[7/7] Creating build\\easyos.iso (boots the installer)...\n");
    if (!make_iso("build\\installer.elf", "installer.elf", "build\\easyos.elf",
                  TEMPLATE_LIMINE_CONF_SPLIT, "build\\easyos.iso", limine_exe)) {
        goto done;
    }

    printf("\n============================================================\n");
    printf(" [OK] Build finished successfully.\n");
    print_output("build\\easyos.elf");
    print_output("build\\installer.elf");
    print_output("build\\easyos.iso");
    printf("============================================================\n");
    printf(" Run it:  easyos run disk   (boot the installer; format + install)\n");
    printf(" Afterwards:  easyos run bootdisk   (boot the installed disk)\n");
    result = 0;

done:
    free_string_list(kernel_objects, kernel_count);
    free_string_list(installer_objects, installer_count);
    return result;
}

static int do_build(void) {
    if (!check_build_inputs()) {
        return 1;
    }

    bool split = project_has_split_layout();
    if (!split && !file_exists("main.c")) {
        fprintf(stderr, "[ERROR] No sources to build: expected a kernel\\ + installer\\\n");
        fprintf(stderr, "        project (create one with 'easyos init <folder>') or a\n");
        fprintf(stderr, "        main.c in the current directory.\n");
        return 1;
    }
    if (!split) {
        printf("[note] Building the old single-file layout (main.c); 'easyos init'\n");
        printf("       now creates kernel\\ + installer\\ projects.\n");
    }

    if (!remove_tree("build")) {
        fprintf(stderr, "[ERROR] Could not remove the old build\\ directory.\n");
        fprintf(stderr, "        Close programs using its files and retry.\n");
        return 1;
    }
    if (!ensure_dir("build")) {
        fprintf(stderr, "[ERROR] Could not create build\\.\n");
        return 1;
    }

    return split ? build_split_project() : build_single_project();
}

static int cmd_build(int argc, char **argv) {
    if (argc >= 3 && iequals(argv[2], "clean")) {
        if (!remove_tree("build")) {
            fprintf(stderr, "[ERROR] Could not remove build\\ "
                            "(close programs using its files).\n");
            return 1;
        }
        printf("[clean] Removed build\\.\n");
        return 0;
    }
    return do_build();
}

/* -------------------------------------------------------------------------- */
/* run                                                                          */
/* -------------------------------------------------------------------------- */

static bool find_disk_image(char *out, size_t cap) {
    if (file_exists("disk.img")) {
        snprintf(out, cap, "disk.img");
        return true;
    }
    if (file_exists("build\\disk.img")) {
        snprintf(out, cap, "build\\disk.img");
        return true;
    }
    return false;
}

static int cmd_run(int argc, char **argv) {
    bool bootdisk = false;
    bool with_disk = false;
    for (int i = 2; i < argc; i++) {
        if (iequals(argv[i], "bootdisk")) {
            bootdisk = true;
        } else if (iequals(argv[i], "disk")) {
            with_disk = true;
        } else {
            fprintf(stderr,
                    "[easyos] Ignoring unknown argument '%s' "
                    "(supported: disk, bootdisk).\n", argv[i]);
        }
    }

    /* QEMU is needed in both modes; locate it before doing any work (like run.bat). */
    char qemu[PATH_BUF];
    locate_tools(qemu, sizeof(qemu));
    if (qemu[0] == '\0') {
        fprintf(stderr, "[ERROR] qemu-system-x86_64 was not found.\n");
        fprintf(stderr, "        Install QEMU or add it to PATH, then run:\n");
        fprintf(stderr, "        qemu-system-x86_64 -M pc -m 512M -cdrom build\\easyos.iso -boot d\n");
        return 1;
    }

    char cmd[CMD_BUF];

    if (bootdisk) {
        char disk[PATH_BUF];
        if (!find_disk_image(disk, sizeof(disk))) {
            fprintf(stderr, "[ERROR] No disk image found.\n");
            fprintf(stderr, "        'easyos run bootdisk' boots the project disk image directly\n");
            fprintf(stderr, "        (no ISO). Install EasyOs onto disk.img first ('easyos run disk',\n");
            fprintf(stderr, "        then 'format' + 'install' in the installer), then try again.\n");
            return 1;
        }
        printf("Starting QEMU from %s only, no ISO (close the window to exit)...\n",
               disk);
        snprintf(cmd, sizeof(cmd),
                 "\"%s\" -M pc -m 512M -drive file=\"%s\",format=raw,if=ide,index=0,"
                 "media=disk -boot c -vga std -no-reboot",
                 qemu, disk);
        return run_process(cmd, false, NULL, 0, false) ? 0 : 1;
    }

    int rc = do_build();
    if (rc != 0) {
        return rc;
    }

    bool have_disk = false;
    char disk[PATH_BUF];
    if (with_disk) {
        if (!find_disk_image(disk, sizeof(disk))) {
            fprintf(stderr, "[ERROR] No disk image found for 'easyos run disk'.\n");
            fprintf(stderr, "        Create a blank one of at least 4 MiB at disk.img in\n");
            fprintf(stderr, "        the project folder, e.g.:\n");
            fprintf(stderr, "          fsutil file createnew disk.img 67108864\n");
            fprintf(stderr, "        The installer's 'format' + 'install' commands then\n");
            fprintf(stderr, "        write EasyOs onto it.\n");
            return 1;
        }
        have_disk = true;
    }

    if (have_disk) {
        printf("Starting QEMU with build\\easyos.iso + %s (close the window to exit)...\n",
               disk);
        snprintf(cmd, sizeof(cmd),
                 "\"%s\" -M pc -m 512M -cdrom \"build\\easyos.iso\" -boot d -vga std "
                 "-no-reboot -drive file=\"%s\",format=raw,if=ide,index=0,media=disk",
                 qemu, disk);
    } else {
        printf("Starting QEMU with build\\easyos.iso (close the window to exit)...\n");
        snprintf(cmd, sizeof(cmd),
                 "\"%s\" -M pc -m 512M -cdrom \"build\\easyos.iso\" -boot d -vga std "
                 "-no-reboot",
                 qemu);
    }
    return run_process(cmd, false, NULL, 0, false) ? 0 : 1;
}

/* -------------------------------------------------------------------------- */
/* main                                                                         */
/* -------------------------------------------------------------------------- */

static void usage(void) {
    printf("easyOs %s - EasyOs project tool\n\n", EASYOS_VERSION);
    printf("Usage: easyos <command> [arguments]\n\n");
    printf("Commands:\n");
    printf("  doctor             check that all required tools and the SDK are installed\n");
    printf("  init [folder]      create a project folder (kernel\\ + installer\\ + files\\ + .vscode)\n");
    printf("  build [clean]      compile kernel\\ + installer\\ (like build.bat)\n");
    printf("                     outputs: build\\easyos.elf, build\\installer.elf,\n");
    printf("                     build\\easyos.iso (boots the installer)\n");
    printf("  run [disk]         build and start QEMU with build\\easyos.iso (like run.bat)\n");
    printf("  run bootdisk       boot the project disk image directly (no ISO, no build)\n");
    printf("  help               show this help\n");
    printf("  version            print the version\n\n");
    printf("The build ISO boots the installer ('format' + 'install' commands);\n");
    printf("'install' writes the kernel compiled from kernel\\ and the data\n");
    printf("files from files\\ onto the disk, so the installed disk boots the\n");
    printf("kernel and carries your files, never the installer.\n");
    printf("The SDK (library, headers, Limine) lives in %%LOCALAPPDATA%%\\EasyOs\n");
    printf("and is installed by install.bat from the EasyOs repository.\n");
}

int main(int argc, char **argv) {
    /* Unbuffered stdout so our messages stay interleaved with the tools'
     * output (compilers, xorriso, limine) in the correct order. */
    setvbuf(stdout, NULL, _IONBF, 0);

    if (argc < 2) {
        usage();
        return 1;
    }

    const char *cmd = argv[1];
    if (iequals(cmd, "help") || iequals(cmd, "--help") || iequals(cmd, "-h")) {
        usage();
        return 0;
    }
    if (iequals(cmd, "version") || iequals(cmd, "--version")) {
        printf("easyos %s\n", EASYOS_VERSION);
        return 0;
    }

    if (!setup_paths()) {
        return 1;
    }

    if (iequals(cmd, "doctor")) {
        return cmd_doctor();
    }
    if (iequals(cmd, "init")) {
        return cmd_init(argc, argv);
    }
    if (iequals(cmd, "build")) {
        return cmd_build(argc, argv);
    }
    if (iequals(cmd, "run")) {
        return cmd_run(argc, argv);
    }

    fprintf(stderr, "easyos: unknown command '%s'\n\n", cmd);
    usage();
    return 1;
}
