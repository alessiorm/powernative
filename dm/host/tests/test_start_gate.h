// One-shot rendezvous for concurrent recording tests. macOS lacks pthread_barrier_t.
#pragma once
#include <pthread.h>

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t ready;
    unsigned remaining;
} test_start_gate;

#define TEST_START_GATE(n) {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, (n)}

static inline void test_start_wait(test_start_gate *gate) {
    pthread_mutex_lock(&gate->mutex);
    if (--gate->remaining == 0) pthread_cond_broadcast(&gate->ready);
    while (gate->remaining) pthread_cond_wait(&gate->ready, &gate->mutex);
    pthread_mutex_unlock(&gate->mutex);
}

// Call after joining every worker.
static inline void test_start_destroy(test_start_gate *gate) {
    pthread_cond_destroy(&gate->ready);
    pthread_mutex_destroy(&gate->mutex);
}
