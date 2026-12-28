// The launcher selects exactly one program before publishing Native.load to callers.
#include <string.h>
#include "catalog.inc"

const dm_profile_t *dm_selected;

__attribute__((visibility("default")))
int nxhost_select(const char *title, int program) {
    for (size_t i = 0; i < sizeof catalog / sizeof *catalog; ++i) {
        const dm_profile_t *p = &catalog[i];
        if (p->program == program && !strcmp(p->title, title)) {
            if (dm_selected) return dm_selected == p;
            dm_selected = p;
            return 1;
        }
    }
    return 0;
}

const char *dm_catalog_program(int index) {
    for (size_t i = 0; i < sizeof catalog / sizeof *catalog; ++i)
        if (catalog[i].program == index && !strcmp(catalog[i].title, dm_selected->title))
            return catalog[i].p_name;
    return NULL;
}
