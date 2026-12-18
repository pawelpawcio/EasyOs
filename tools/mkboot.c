/*
 * mkboot - generate build\limine-bios.bin for easyos_install().
 *
 * This is a host tool (it runs on Windows, not in the kernel). It runs
 * Limine's own limine.exe "bios-install --force" on a temporary zeroed disk
 * image and extracts the two pieces the BIOS boot code consists of:
 *
 *   [0x0000, 0x01B8)  MBR boot code (440 bytes; partition table untouched)
 *   [0x1000, 0x7517)  Limine BIOS stage 2 (0x6517 bytes)
 *
 * The output is one padded blob: the 440 MBR bytes, zero padding up to byte
 * offset 0x1000, then the stage 2 bytes. The kernel writes the first part
 * into the MBR (keeping its partition table) and the stage 2 to byte offset
 * 0x1000 (LBA 8) of the target disk.
 *
 * Usage:
 *   mkboot <limine.exe> <temp-image> <output.bin>
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static bool run_bios_install(const char *limine_path, const char *image_path) {
    char command[2048];
    int length = snprintf(command, sizeof(command),
                          "\"%s\" bios-install \"%s\" --force --quiet",
                          limine_path, image_path);
    if (length <= 0 || (size_t)length >= sizeof(command)) {
        fprintf(stderr, "[ERROR] Paths are too long for the limine.exe command line.\n");
        return false;
    }

    STARTUPINFOA startup;
    PROCESS_INFORMATION process;
    memset(&startup, 0, sizeof(startup));
    memset(&process, 0, sizeof(process));
    startup.cb = (DWORD)sizeof(startup);

    if (!CreateProcessA(NULL, command, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &startup, &process)) {
        fprintf(stderr, "[ERROR] Could not start %s (error %lu).\n",
                limine_path, (unsigned long)GetLastError());
        return false;
    }

    DWORD wait = WaitForSingleObject(process.hProcess, 60000u);
    DWORD exit_code = 1;
    bool ok = false;
    if (wait == WAIT_OBJECT_0) {
        if (GetExitCodeProcess(process.hProcess, &exit_code) != 0) {
            ok = exit_code == 0;
        }
    } else {
        TerminateProcess(process.hProcess, 1);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    if (!ok) {
        fprintf(stderr,
                "[ERROR] limine.exe bios-install failed (exit code %lu).\n",
                (unsigned long)exit_code);
    }
    return ok;
}

static int make_blob(const char *limine_path, const char *image_path,
                     const char *output_path) {
    if (!create_zero_image(image_path)) {
        fprintf(stderr, "[ERROR] Could not create temporary image %s.\n", image_path);
        return 1;
    }
    if (!run_bios_install(limine_path, image_path)) {
        (void)remove(image_path);
        return 1;
    }

    FILE *input = fopen(image_path, "rb");
    if (input == NULL) {
        fprintf(stderr, "[ERROR] Could not open temporary image %s.\n", image_path);
        return 1;
    }
    uint8_t *image = (uint8_t *)malloc(TEMP_IMAGE_BYTES);
    if (image == NULL) {
        fclose(input);
        fprintf(stderr, "[ERROR] Out of memory.\n");
        return 1;
    }
    size_t got = fread(image, 1, TEMP_IMAGE_BYTES, input);
    fclose(input);
    (void)remove(image_path);
    if (got != TEMP_IMAGE_BYTES) {
        free(image);
        fprintf(stderr, "[ERROR] Temporary image is incomplete.\n");
        return 1;
    }

    if (image[STAGE_OFFSET] == 0 && image[STAGE_OFFSET + 1u] == 0) {
        free(image);
        fprintf(stderr, "[ERROR] limine.exe did not install the BIOS stage 2.\n");
        return 1;
    }
    for (size_t i = BLOB_SIZE; i < TEMP_IMAGE_BYTES; i++) {
        if (image[i] != 0) {
            free(image);
            fprintf(stderr,
                    "[ERROR] Limine BIOS stage 2 is larger than expected; "
                    "update the stage size in tools\\mkboot.c.\n");
            return 1;
        }
    }

    uint8_t *blob = (uint8_t *)calloc(BLOB_SIZE, 1);
    if (blob == NULL) {
        free(image);
        fprintf(stderr, "[ERROR] Out of memory.\n");
        return 1;
    }
    memcpy(blob, image, MBR_CODE_BYTES);
    memcpy(blob + STAGE_OFFSET, image + STAGE_OFFSET, STAGE_SIZE);
    free(image);

    FILE *output = fopen(output_path, "wb");
    if (output == NULL) {
        free(blob);
        fprintf(stderr, "[ERROR] Could not create %s.\n", output_path);
        return 1;
    }
    bool ok = fwrite(blob, 1, BLOB_SIZE, output) == BLOB_SIZE;
    if (fclose(output) != 0) {
        ok = false;
    }
    free(blob);
    if (!ok) {
        fprintf(stderr, "[ERROR] Could not write %s.\n", output_path);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 4) {
        fprintf(stderr, "Usage: mkboot <limine.exe> <temp-image> <output.bin>\n");
        return 1;
    }
    if (GetFileAttributesA(argv[1]) == INVALID_FILE_ATTRIBUTES) {
        fprintf(stderr, "[ERROR] limine.exe not found: %s\n", argv[1]);
        return 1;
    }
    return make_blob(argv[1], argv[2], argv[3]);
}
