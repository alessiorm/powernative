// The String[] and String arguments of a JNI call (Native.start) as malloc'd UTF-8 copies. Each element's local reference is freed as soon as it is copied (an env array
// can be longer than the local reference table). A null element, a failed JNI call or a failed allocation is an error, never a dropped entry or an empty string: the caller
// refuses the call. After JNI_STRS_JNI the call's exception is still pending; the caller clears it or lets it reach Java
// (dm/tools/tests/test_android_jni_strs.py runs android/app/src/jvmtest/c/t_jni_strs.c on the host)
#pragma once
#include <jni.h>
#include <stdlib.h>
#include <string.h>

enum { JNI_STRS_NULL = -1, JNI_STRS_JNI = -2, JNI_STRS_NOMEM = -3 };

typedef struct { int n; char **v; } jni_strs;   // v[n] is NULL

static inline void jni_strs_free(jni_strs *s) {
    if (s->v) for (int i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v); s->v = NULL; s->n = 0;
}

// 0 and *out a copy; JNI_STRS_NULL for a null string (*out NULL); JNI_STRS_JNI when GetStringUTFChars failed (its exception pending); JNI_STRS_NOMEM
static inline int jni_str_dup(JNIEnv *env, jstring s, char **out) {
    *out = NULL;
    if (!s) return JNI_STRS_NULL;
    const char *c = (*env)->GetStringUTFChars(env, s, NULL);
    if (!c) return JNI_STRS_JNI;
    *out = strdup(c);
    (*env)->ReleaseStringUTFChars(env, s, c);
    return *out ? 0 : JNI_STRS_NOMEM;
}

// Every element of a; 0 or one of the errors above, with nothing allocated (out->v NULL)
static inline int jni_strs_get(JNIEnv *env, jobjectArray a, jni_strs *out) {
    out->n = 0; out->v = NULL;
    if (!a) return JNI_STRS_NULL;
    jsize n = (*env)->GetArrayLength(env, a);
    if (n < 0) return JNI_STRS_JNI;
    char **v = calloc((size_t)n + 1, sizeof *v);
    if (!v) return JNI_STRS_NOMEM;
    jni_strs s = { (int)n, v };
    for (jsize i = 0; i < n; i++) {
        jstring e = (jstring)(*env)->GetObjectArrayElement(env, a, i);
        if ((*env)->ExceptionCheck(env)) { if (e) (*env)->DeleteLocalRef(env, e); jni_strs_free(&s); return JNI_STRS_JNI; }
        int r = jni_str_dup(env, e, &v[i]);
        if (e) (*env)->DeleteLocalRef(env, e);
        if (r) { jni_strs_free(&s); return r; }
    }
    *out = s;
    return 0;
}
