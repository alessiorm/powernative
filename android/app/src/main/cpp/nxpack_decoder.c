// Run the shell tool's decoder protocol in the app's dedicated decoder process.
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

struct decoder {
    const char *title, *modules, *log;
    int socket;
};

static void *serve(void *data) {
    const struct decoder *job = data;
    unsigned char first;
    // Wait for a decoder request before loading guest code. Peek leaves its header intact.
    ssize_t received;
    do { received = recv(job->socket, &first, 1, MSG_PEEK); } while (received < 0 && errno == EINTR);
    if (received != 1) return NULL;

    int log = open(job->log, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (log < 0 || dup2(log, STDERR_FILENO) < 0 ||
        dup2(job->socket, STDIN_FILENO) < 0 || dup2(job->socket, STDOUT_FILENO) < 0 ||
        setenv("DM_OODLE_SERVE", "1", 1) != 0) _exit(1);
    close(log);
    void *host = dlopen("libnxhost.so", RTLD_NOW | RTLD_LOCAL);
    int (*select_profile)(const char *, int) = host ? dlsym(host, "nxhost_select") : NULL;
    if (!select_profile || !select_profile(job->title, 0)) {
        fprintf(stderr, "[RED] could not select the decoder profile for %s\n", job->title);
        _exit(1);
    }
    int (*entry)(int, char **) = host ? dlsym(host, "nxhost_main") : NULL;
    if (!entry) {
        fprintf(stderr, "[RED] could not load the Android game host: %s\n", dlerror());
        _exit(1);
    }

    char *args[] = {"nxpack_decoder", (char *)job->modules, NULL};
    _exit(entry(2, args));
}

JNIEXPORT void JNICALL Java_dev_nxnative_android_PackDecoderService_serve0(
        JNIEnv *env, jclass type, jbyteArray title, jbyteArray modules, jbyteArray log, jint socket) {
    (void)type;
    struct decoder job = {
        .title = (const char *)(*env)->GetByteArrayElements(env, title, NULL),
        .modules = (const char *)(*env)->GetByteArrayElements(env, modules, NULL),
        .log = (const char *)(*env)->GetByteArrayElements(env, log, NULL),
        .socket = socket,
    };
    if (job.title && job.modules && job.log) {
        pthread_attr_t attr;
        if (pthread_attr_init(&attr) == 0) {
            pthread_t thread;
            if (pthread_attr_setstacksize(&attr, 8u << 20) == 0 &&
                pthread_create(&thread, &attr, serve, &job) == 0)
                pthread_join(thread, NULL);
            pthread_attr_destroy(&attr);
        }
    }
    if (job.title) (*env)->ReleaseByteArrayElements(env, title, (jbyte *)job.title, JNI_ABORT);
    if (job.modules) (*env)->ReleaseByteArrayElements(env, modules, (jbyte *)job.modules, JNI_ABORT);
    if (job.log) (*env)->ReleaseByteArrayElements(env, log, (jbyte *)job.log, JNI_ABORT);
}
