#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static inline void dm_error_application_code(char *out, size_t cap, const char raw[8], uint32_t number) {
    char category[9] = {0};
    for (size_t i = 0; i < 8 && raw[i]; i++) {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x21 || c > 0x7e) { category[0] = 0; break; }
        category[i] = (char)c;
    }
    if (number && number <= 9999 && category[0]) snprintf(out, cap, "2-%s-%04u", category, (unsigned)number);
    else snprintf(out, cap, "%u", (unsigned)number);
}
