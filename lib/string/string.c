/* easyOs - minimal freestanding memory and string routines. */
#include <easyos/string.h>
#include <stdint.h>

void *memset(void *destination, int value, size_t count) {
    volatile unsigned char *out = (volatile unsigned char *)destination;
    unsigned char byte = (unsigned char)value;
    while (count-- > 0) {
        *out++ = byte;
    }
    return destination;
}

void *memcpy(void *restrict destination, const void *restrict source, size_t count) {
    unsigned char *out = (unsigned char *)destination;
    const unsigned char *in = (const unsigned char *)source;
    while (count-- > 0) {
        *out++ = *in++;
    }
    return destination;
}

void *memmove(void *destination, const void *source, size_t count) {
    unsigned char *out = (unsigned char *)destination;
    const unsigned char *in = (const unsigned char *)source;

    if (out == in || count == 0) {
        return destination;
    }

    if (out < in) {
        while (count-- > 0) {
            *out++ = *in++;
        }
    } else {
        out += count;
        in += count;
        while (count-- > 0) {
            *--out = *--in;
        }
    }
    return destination;
}

int memcmp(const void *left, const void *right, size_t count) {
    const unsigned char *a = (const unsigned char *)left;
    const unsigned char *b = (const unsigned char *)right;
    while (count-- > 0) {
        if (*a != *b) {
            return (int)*a - (int)*b;
        }
        a++;
        b++;
    }
    return 0;
}

size_t strlen(const char *text) {
    size_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

int strcmp(const char *left, const char *right) {
    while (*left != '\0' && *left == *right) {
        left++;
        right++;
    }
    return (int)(unsigned char)*left - (int)(unsigned char)*right;
}

int strncmp(const char *left, const char *right, size_t count) {
    while (count > 0 && *left != '\0' && *left == *right) {
        left++;
        right++;
        count--;
    }
    if (count == 0) {
        return 0;
    }
    return (int)(unsigned char)*left - (int)(unsigned char)*right;
}

char *strcpy(char *restrict destination, const char *restrict source) {
    char *out = destination;
    while ((*out++ = *source++) != '\0') {
    }
    return destination;
}

char *strncpy(char *restrict destination, const char *restrict source, size_t count) {
    char *out = destination;
    while (count > 0 && *source != '\0') {
        *out++ = *source++;
        count--;
    }
    while (count > 0) {
        *out++ = '\0';
        count--;
    }
    return destination;
}
