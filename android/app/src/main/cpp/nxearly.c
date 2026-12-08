// libnxearly.so: Native.chdirEarly, the game process's working folder set in NxApp before any Vulkan instance (HWUI's or the host's). The PowerVR driver reads
// powervr.ini from the working folder, its Vulkan hints once per process at the first vkCreateInstance (bcdec/TREIBER-26.1-RE-2026-12-09.md §0); nxlaunch.c's chdir
// comes later, with the host. Not tied to a game's host, so the process can load it before it knows its game
#include <jni.h>
#include <errno.h>
#include <unistd.h>

JNIEXPORT jint JNICALL Java_dev_nxnative_android_Native_chdirEarly(JNIEnv *env, jclass cls, jstring path) {   // 0, or chdir's errno
    (void)cls;
    const char *p = (*env)->GetStringUTFChars(env, path, NULL);
    if (!p) return ENOMEM;
    int err = chdir(p) ? errno : 0;
    (*env)->ReleaseStringUTFChars(env, path, p);
    return err;
}
