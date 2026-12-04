#include "../err_code.h"
#include <assert.h>
#include <string.h>

int main(void) {
    char out[24];
    dm_error_application_code(out, sizeof out, "AW7KA\0\0", 12);
    assert(!strcmp(out, "2-AW7KA-0012"));
    dm_error_application_code(out, sizeof out, "ABCDEFGH", 9999);
    assert(!strcmp(out, "2-ABCDEFGH-9999"));
    dm_error_application_code(out, sizeof out, "BAD CAT", 6);
    assert(!strcmp(out, "6"));
    dm_error_application_code(out, sizeof out, "AW7KA\0\0", 10000);
    assert(!strcmp(out, "10000"));
    return 0;
}
