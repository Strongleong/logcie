// Thread safety is opt-in. Without LOGCIE_THREAD_SAFE, two threads logging at
// once will interleave their output or worse; with it, logcie_log takes a lock
// across the whole formatter, so a line is never split by another thread.
//
// POSIX builds use pthreads; Windows builds use native threads.
//
// The lock covers logging, not reconfiguration: add and remove sinks before
// starting threads and after joining them, never in between.

#define _GNU_SOURCE

#include <stdbool.h>
#include <stdint.h>

#define LOGCIE_MODULE "worker"
#define LOGCIE_THREAD_SAFE
#define LOGCIE_IMPLEMENTATION
#include <logcie.h>

#define THREADS 4
#define LINES   50

#ifdef _WIN32
#include <windows.h>
#define WORKER_RET_TYPE    DWORD WINAPI
#define WORKER_ARG_TYPE    LPVOID
#define WORKER_RET_VALUE   0
#define THREAD_HANDLE_TYPE HANDLE

typedef WORKER_RET_TYPE(worker_fn_t)(WORKER_ARG_TYPE);

bool create_thread(HANDLE *thread, intptr_t t, worker_fn_t worker_fn) {
  *thread = CreateThread(NULL, 0, worker_fn, (LPVOID)t, 0, NULL);
  return *thread != NULL;
}

void join_threads(HANDLE threads) {
  WaitForMultipleObjects(THREADS, threads, TRUE, INFINITE);

  for (int t = 0; t < THREADS; t++) {
    CloseHandle(threads[t]);
  }
}
#else
#include <pthread.h>
#define WORKER_RET_TYPE    void *
#define WORKER_ARG_TYPE    void *
#define WORKER_RET_VALUE   NULL
#define THREAD_HANDLE_TYPE pthread_t

typedef WORKER_RET_TYPE(worker_fn_t)(WORKER_ARG_TYPE);

bool create_thread(pthread_t *thread, intptr_t t, worker_fn_t worker_fn) {
  return pthread_create(thread, NULL, worker_fn, (void *)t) == 0;
}

void join_threads(pthread_t *threads) {
  for (int t = 0; t < THREADS; t++) {
    pthread_join(threads[t], NULL);
  }
}
#endif

static WORKER_RET_TYPE worker(WORKER_ARG_TYPE arg) {
  intptr_t id = (intptr_t)arg;

  for (int i = 0; i < LINES; i++) {
    LOGCIE_INFO("thread %lld, line %d", (long long)id, i);
  }

  return WORKER_RET_VALUE;
}

int main(void) {
  THREAD_HANDLE_TYPE threads[THREADS];

  // A writer runs while the lock is held, so it needs no locking of its own
  logcie_get_default_sink()->formatter.data = "[$L] ($M:$T) $m";

  for (intptr_t t = 0; t < THREADS; t++) {
    if (!create_thread(&threads[t], t, worker)) {
      LOGCIE_FATAL("could not start thread %lld", (long long)t);
      return 1;
    }
  }

  join_threads(threads);

  LOGCIE_INFO("%d threads wrote %d lines each, none of them torn", THREADS, LINES);
  return 0;
}
