/*
 * easyos - EasyOs command line tool (Windows host program).
 *
 * This is the 'easyos' command that install.bat installs into
 * %LOCALAPPDATA%\EasyOs\bin and adds to PATH. It provides:
 *
 *   easyos doctor             check that every required tool is installed
 *   easyos init [folder]      create a project folder (.vscode + main.c)
 *   easyos build [clean]      build the project's main.c (like build.bat)
 *   easyos run [disk]         build + start QEMU (like run.bat)
 *   easyos run bootdisk       boot the project disk image directly
 *   easyos help | version
 *
 * 'easyos build' / 'easyos run' work on the project in the current
 * directory: they need main.c there and they use the EasyOs SDK installed
 * by install.bat (prebuilt libeasyos.a, public headers, the shared linker
 * script and the Limine files under %LOCALAPPDATA%\EasyOs).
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

#define EASYOS_VERSION "1.0.0"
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

static const char TEMPLATE_MAIN_C[] =
"/*\n"
" * EasyOs kernel - created by 'easyos init'.\n"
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

static const char TEMPLATE_LIMINE_CONF[] =
"# Limine configuration for an EasyOs kernel (default template of 'easyos build').\n"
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
"    module_string: uefi-loader\n";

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

    char main_c[PATH_BUF];
    join_path(main_c, sizeof(main_c), dir, "main.c");
    if (file_exists(main_c)) {
        fprintf(stderr, "[ERROR] main.c already exists in '%s'.\n", dir);
        fprintf(stderr, "        'easyos init' refuses to overwrite an existing kernel;\n");
        fprintf(stderr, "        choose an empty folder instead.\n");
        return 1;
    }

    if (!write_text_file(main_c, TEMPLATE_MAIN_C)) {
        fprintf(stderr, "[ERROR] Could not write %s\n", main_c);
        return 1;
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

    printf("[OK] Project created in %s\n", dir);
    printf("  main.c                the kernel source (edit it, then 'easyos build')\n");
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
    printf("  easyos build         compile main.c into build\\easyos.iso\n");
    printf("  easyos run           build and start QEMU\n");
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

/* Port of build.bat's :make_iso: hybrid BIOS + UEFI ISO with Limine. */
static bool make_iso(const char *kernel_elf, const char *output_iso,
                     const char *limine_exe) {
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
    } else if (!write_text_file(conf_dst, TEMPLATE_LIMINE_CONF)) {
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

    join_path(dst, sizeof(dst), stage, "boot\\easyos.elf");
    if (!copy_file(kernel_elf, dst)) {
        fprintf(stderr, "[ERROR] Could not copy the kernel into the ISO.\n");
        return false;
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
    if (!file_exists("main.c")) {
        fprintf(stderr, "[ERROR] main.c was not found in the current directory.\n");
        fprintf(stderr, "        'easyos build' works inside an EasyOs project folder\n");
        fprintf(stderr, "        (create one with 'easyos init <folder>').\n");
        return false;
    }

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

static int do_build(void) {
    if (!check_build_inputs()) {
        return 1;
    }

    char limine_exe[PATH_BUF];
    join_path(limine_exe, sizeof(limine_exe), g_limine_dir, "limine.exe");

    if (!remove_tree("build")) {
        fprintf(stderr, "[ERROR] Could not remove the old build\\ directory.\n");
        fprintf(stderr, "        Close programs using its files and retry.\n");
        return 1;
    }
    if (!ensure_dir("build")) {
        fprintf(stderr, "[ERROR] Could not create build\\.\n");
        return 1;
    }

    printf("[1/4] Compiling main.c...\n");
    char cmd[CMD_BUF];
    snprintf(cmd, sizeof(cmd),
             "\"%s\" -target x86_64-unknown-none-elf -std=c11 -O2 -g "
             "-ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie "
             "-fno-common -fno-asynchronous-unwind-tables -fno-unwind-tables -m64 "
             "-march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone "
             "-mcmodel=kernel -ffunction-sections -fdata-sections -Wall -Wextra "
             "-Werror -I\"%s\" -I\"%s\" -c \"main.c\" -o \"build\\main.obj\"",
             g_tools.clang, g_include, g_limine_dir);
    if (!run_process(cmd, false, NULL, 0, false)) {
        fprintf(stderr, "[ERROR] C compilation failed.\n");
        return 1;
    }

    printf("[2/4] Linking build\\easyos.elf...\n");
    snprintf(cmd, sizeof(cmd),
             "\"%s\" -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 "
             "-z noexecstack --gc-sections -T \"%s\" -o \"build\\easyos.elf\" "
             "\"build\\main.obj\" \"%s\"",
             g_tools.lld, g_linker, g_lib_a);
    if (!run_process(cmd, false, NULL, 0, false)) {
        fprintf(stderr, "[ERROR] Linking failed.\n");
        return 1;
    }
    if (!file_exists("build\\easyos.elf")) {
        fprintf(stderr, "[ERROR] build\\easyos.elf was not created.\n");
        return 1;
    }

    printf("[3/4] Generating build\\limine-bios.bin...\n");
    if (!make_limine_bios_blob(limine_exe, "build\\limine-temp.img",
                               "build\\limine-bios.bin")) {
        return 1;
    }

    printf("[4/4] Creating build\\easyos.iso with Limine (BIOS + UEFI)...\n");
    if (!make_iso("build\\easyos.elf", "build\\easyos.iso", limine_exe)) {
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
            fprintf(stderr, "        (no ISO). Put one at disk.img in the project folder or at\n");
            fprintf(stderr, "        build\\disk.img, then try again.\n");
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
            fprintf(stderr, "        Put one at disk.img in the project folder or at\n");
            fprintf(stderr, "        build\\disk.img (a FAT16 image works), then try again.\n");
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
    printf("  init [folder]      create a project folder (.vscode settings + main.c)\n");
    printf("  build [clean]      build the project main.c (like build.bat, project kernel)\n");
    printf("                     outputs: build\\easyos.elf, build\\easyos.iso\n");
    printf("  run [disk]         build and start QEMU with build\\easyos.iso (like run.bat)\n");
    printf("  run bootdisk       boot the project disk image directly (no ISO, no build)\n");
    printf("  help               show this help\n");
    printf("  version            print the version\n\n");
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
