// launch_log.h's lines, captured (dm/tools/tests/test_android_jni_strs.py): the build line takes only the launcher's own NX_BUILD_TAG (the first entry), the env lines are the
// launcher's echo, and the pack folder and a working directory that cannot be entered print as <path>; no canary of the player's reaches the log
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../main/cpp/launch_log.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void) {
    char *envv[] = {"NX_BUILD_TAG=Banana Native test \xc2\xb7 main@abc1234 \xc2\xb7 signer 0011223344556677", "DM_SAVE=/data/CanaryHome", "NX_BUILD_TAG=CanaryBuild",
                    "DM_COOP=join:198.51.100.77:4567", NULL};
    char *echov[] = {"NX_BUILD_TAG=<set>", "DM_SAVE=<path>", "<unknown-setting>=<text>", "DM_COOP=join\n[adv] forged", NULL};
    char *argv[] = {"nxhost", "/storage/emulated/0/CanaryPack/0400", NULL};
    jni_strs env = {4, envv}, echo = {4, echov}, args = {2, argv};
    char *buf = NULL; size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    launch_log_build(f, &env);
    launch_log_env(f, &echo);
    launch_log_args(f, &args);
    launch_log_chdir(f, "/data/user/0/CanaryCwd", 2);
    fclose(f);
    fputs(buf, stderr);
    CHECK(strstr(buf, "[nxlaunch] build Banana Native test \xc2\xb7 main@abc1234 \xc2\xb7 signer 0011223344556677\n"));
    CHECK(strstr(buf, "[nxlaunch] env DM_COOP=join [adv] forged\n"));   // one line each
    CHECK(strstr(buf, "[nxlaunch] arg 0: nxhost\n") && strstr(buf, "[nxlaunch] arg 1: <path>\n"));
    CHECK(strstr(buf, "[nxlaunch] chdir <path>: "));
    const char *canaries[] = {"Canary", "198.51.100.77", "4567", "/storage", "/data"};
    for (size_t i = 0; i < sizeof canaries / sizeof *canaries; i++) CHECK(!strstr(buf, canaries[i]));
    // a player's NX_BUILD_TAG line alone (the launcher's missing) gives no build line
    char *env2v[] = {"DM_FOO=1", "NX_BUILD_TAG=CanaryBuild", NULL}; jni_strs env2 = {2, env2v};
    char *b2 = NULL; size_t l2 = 0; FILE *f2 = open_memstream(&b2, &l2);
    launch_log_build(f2, &env2); fclose(f2);
    CHECK(l2 == 0);
    free(buf); free(b2);
    if (fails) return 1;
    puts("ok");
    return 0;
}
