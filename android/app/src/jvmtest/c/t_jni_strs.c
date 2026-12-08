// jni_strs.h against a stand-in JNIEnv (dm/tools/tests/test_android_jni_strs.py): every element's local reference is freed, a null element or a failed JNI call or
// allocation is an error (never a dropped entry or an empty string), and a failed call's exception is left pending for the caller to translate
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../main/cpp/jni_strs.h"

#define N 5000
static const char *g_elems[N];
static int g_n, g_live, g_pending, g_fail_get_at = -1, g_fail_chars_at = -1, g_calls;

static jsize JNICALL f_len(JNIEnv *e, jarray a) { (void)e; (void)a; return g_n; }
static jobject JNICALL f_get(JNIEnv *e, jobjectArray a, jsize i) {
    (void)e; (void)a;
    if (i == g_fail_get_at) { g_pending = 1; return NULL; }
    if (!g_elems[i]) return NULL;
    g_live++; return (jobject)(g_elems + i);
}
static const char *JNICALL f_chars(JNIEnv *e, jstring s, jboolean *c) {
    (void)e; (void)c; const char **p = (const char **)s;
    if (p - g_elems == g_fail_chars_at) { g_pending = 1; return NULL; }
    g_calls++; return *p;
}
static void JNICALL f_rel(JNIEnv *e, jstring s, const char *c) { (void)e; (void)s; (void)c; g_calls--; }
static void JNICALL f_del(JNIEnv *e, jobject o) { (void)e; if (o) g_live--; }
static jboolean JNICALL f_check(JNIEnv *e) { (void)e; return (jboolean)g_pending; }

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void) {
    struct JNINativeInterface_ fn; memset(&fn, 0, sizeof fn);
    fn.GetArrayLength = f_len; fn.GetObjectArrayElement = f_get; fn.GetStringUTFChars = f_chars; fn.ReleaseStringUTFChars = f_rel;
    fn.DeleteLocalRef = f_del; fn.ExceptionCheck = f_check;
    const struct JNINativeInterface_ *fp = &fn; JNIEnv *env = (JNIEnv *)&fp;
    jobjectArray arr = (jobjectArray)&fn;

    // a large array: every element copied, no local reference left (the local reference table holds 512)
    for (int i = 0; i < N; i++) g_elems[i] = (i & 1) ? "DM_A=1" : "K=v";
    g_n = N;
    jni_strs s;
    CHECK(jni_strs_get(env, arr, &s) == 0);
    CHECK(s.n == N && s.v && s.v[N] == NULL && !strcmp(s.v[1], "DM_A=1") && !strcmp(s.v[N - 2], "K=v"));
    CHECK(g_live == 0 && g_calls == 0);
    jni_strs_free(&s);
    CHECK(s.v == NULL && s.n == 0);

    // a null element is an error, not a skipped line or ""
    g_n = 3; g_elems[0] = "a"; g_elems[1] = NULL; g_elems[2] = "c";
    CHECK(jni_strs_get(env, arr, &s) == JNI_STRS_NULL);
    CHECK(s.v == NULL && g_live == 0 && !g_pending);

    // a failed element lookup: an error with its exception still pending
    g_elems[1] = "b"; g_fail_get_at = 1;
    CHECK(jni_strs_get(env, arr, &s) == JNI_STRS_JNI);
    CHECK(s.v == NULL && g_live == 0 && g_pending);
    g_pending = 0; g_fail_get_at = -1;

    // a failed conversion (GetStringUTFChars out of memory): the same, the element's reference freed
    g_fail_chars_at = 2;
    CHECK(jni_strs_get(env, arr, &s) == JNI_STRS_JNI);
    CHECK(s.v == NULL && g_live == 0 && g_pending && g_calls == 0);
    g_pending = 0; g_fail_chars_at = -1;

    // a null array, a null string
    CHECK(jni_strs_get(env, NULL, &s) == JNI_STRS_NULL && s.v == NULL);
    char *o = (char *)1;
    CHECK(jni_str_dup(env, NULL, &o) == JNI_STRS_NULL && o == NULL);
    CHECK(jni_str_dup(env, (jstring)(g_elems + 0), &o) == 0 && o && !strcmp(o, "a"));
    free(o);

    if (fails) return 1;
    puts("ok");
    return 0;
}
