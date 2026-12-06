// The start's lines in the game's log (Native.start), which players attach to public issues: what they may say of the arguments
// (dm/tools/tests/test_android_jni_strs.py runs android/app/src/jvmtest/c/t_launch_log.c on the host)
#pragma once
#include <stdio.h>
#include <string.h>
#include "jni_strs.h"

static inline void launch_log_line(FILE *f, const char *head, const char *s) {   // one line, whatever s holds
    fputs(head, f);
    for (const char *c = s; *c; c++) fputc((unsigned char)*c < 0x20 || *c == 0x7f ? ' ' : *c, f);
    fputc('\n', f);
}

// The build line: the launcher's own NX_BUILD_TAG, which it puts first (GameActivity: the build tag and the signer, build metadata); a later one is a player's line
static inline void launch_log_build(FILE *f, const jni_strs *env) {
    if (env->n > 0 && !strncmp(env->v[0], "NX_BUILD_TAG=", 13)) launch_log_line(f, "[nxlaunch] build ", env->v[0] + 13);
}

// The environment as the launcher echoes it (AdvancedSettings.envEcho: names and values a shared log may show), never env itself
static inline void launch_log_env(FILE *f, const jni_strs *echo) {
    for (int i = 0; i < echo->n; i++) launch_log_line(f, "[nxlaunch] env ", echo->v[i]);
}

// args[0] is the program name the launcher passes; args[1] on are folders (the pack's, under the player's storage): <path>
static inline void launch_log_args(FILE *f, const jni_strs *args) {
    for (int i = 0; i < args->n; i++) fprintf(f, "[nxlaunch] arg %d: %s\n", i, i == 0 && !strcmp(args->v[0], "nxhost") ? "nxhost" : "<path>");
}

static inline void launch_log_chdir(FILE *f, const char *dir, int err) {
    (void)dir;   // the app's files folder, which holds the user's profile name on some phones: not logged
    fprintf(f, "[nxlaunch] chdir <path>: %s\n", strerror(err));
}
