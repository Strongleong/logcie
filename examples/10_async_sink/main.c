#define _POSIX_C_SOURCE 200809L

// Logcie has no worker threads of its own. If a sink is slow -- a socket, a
// disk that stalls -- give that sink a thread and let logcie_log return as soon
// as the line is copied.
//
// The pieces logcie provides are enough on their own:
//
//   - a writer is handed one complete line per call, never a fragment, so the
//     queue can store whole lines and nothing has to be reassembled
//   - log.msg is the finished message by the time a writer sees it
//   - writer.flush is called by logcie_flush(), which is where the queue drains
//
// Copy this file, replace slow_write with whatever you actually write to, and
// the rest is yours to tune.

#define _GNU_SOURCE

#define LOGCIE_MODULE "app"
#define LOGCIE_THREAD_SAFE
#define LOGCIE_IMPLEMENTATION
#include <logcie.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
typedef SRWLOCK            Async_Mutex;
typedef CONDITION_VARIABLE Async_Condition;
typedef HANDLE             Async_Thread;

#define WORKER_RET_TYPE    DWORD WINAPI
#define WORKER_ARG_TYPE    LPVOID
#define WORKER_RET_VALUE   0

static void async_mutex_init(Async_Mutex *mutex) {
  InitializeSRWLock(mutex);
}

static void async_mutex_destroy(Async_Mutex *mutex) {
  (void)mutex;
}

static void async_mutex_lock(Async_Mutex *mutex) {
  AcquireSRWLockExclusive(mutex);
}

static void async_mutex_unlock(Async_Mutex *mutex) {
  ReleaseSRWLockExclusive(mutex);
}

static void async_condition_init(Async_Condition *condition) {
  InitializeConditionVariable(condition);
}

static void async_condition_destroy(Async_Condition *condition) {
  (void)condition;
}

static void async_condition_signal(Async_Condition *condition) {
  WakeConditionVariable(condition);
}

static void async_condition_wait(Async_Condition *condition, Async_Mutex *mutex) {
  SleepConditionVariableSRW(condition, mutex, INFINITE, 0);
}

static int async_thread_create(Async_Thread *thread, DWORD(WINAPI *start)(LPVOID), void *arg) {
  *thread = CreateThread(NULL, 0, start, arg, 0, NULL);
  return *thread != NULL;
}

static void async_thread_join(Async_Thread thread) {
  WaitForSingleObject(thread, INFINITE);
  CloseHandle(thread);
}
#else
#include <pthread.h>

#define WORKER_RET_TYPE    void *
#define WORKER_ARG_TYPE    void *
#define WORKER_RET_VALUE   NULL

typedef pthread_mutex_t Async_Mutex;
typedef pthread_cond_t  Async_Condition;
typedef pthread_t       Async_Thread;

static void async_mutex_init(Async_Mutex *mutex) {
  pthread_mutex_init(mutex, NULL);
}

static void async_mutex_destroy(Async_Mutex *mutex) {
  pthread_mutex_destroy(mutex);
}

static void async_mutex_lock(Async_Mutex *mutex) {
  pthread_mutex_lock(mutex);
}

static void async_mutex_unlock(Async_Mutex *mutex) {
  pthread_mutex_unlock(mutex);
}

static void async_condition_init(Async_Condition *condition) {
  pthread_cond_init(condition, NULL);
}

static void async_condition_destroy(Async_Condition *condition) {
  pthread_cond_destroy(condition);
}

static void async_condition_signal(Async_Condition *condition) {
  pthread_cond_signal(condition);
}

static void async_condition_wait(Async_Condition *condition, Async_Mutex *mutex) {
  pthread_cond_wait(condition, mutex);
}

static int async_thread_create(Async_Thread *thread, void *(*start)(void *), void *arg) {
  return pthread_create(thread, NULL, start, arg) == 0;
}

static void async_thread_join(Async_Thread thread) {
  pthread_join(thread, NULL);
}
#endif

#define QUEUE_SLOTS 64
#define LINE_MAX    256

typedef struct {
  char   lines[QUEUE_SLOTS][LINE_MAX];
  size_t len[QUEUE_SLOTS];
  size_t head;
  size_t count;
  size_t dropped;

  Async_Mutex     lock;
  Async_Condition filled;
  Async_Condition drained;
  Async_Thread    thread;

  int running;
} Async_Sink;

// Stands in for the slow thing: a socket, a stalling disk.
static void slow_write(const char *bytes, size_t len) {
#ifdef _WIN32
  Sleep(2);
#else
  struct timespec pause = {0, 2 * 1000 * 1000};
  nanosleep(&pause, NULL);
#endif

  fwrite(bytes, 1, len, stdout);
}

static WORKER_RET_TYPE async_sink_main(WORKER_ARG_TYPE arg) {
  Async_Sink *queue = (Async_Sink *)arg;

  for (;;) {
    async_mutex_lock(&queue->lock);

    while (queue->running && queue->count == 0) {
      async_condition_signal(&queue->drained);
      async_condition_wait(&queue->filled, &queue->lock);
    }

    if (queue->count == 0) {
      async_mutex_unlock(&queue->lock);
      break;
    }

    // Copied out under the lock. Holding a pointer into the ring across the
    // unlock would be a use-after-overwrite.
    char   line[LINE_MAX];
    size_t len = queue->len[queue->head];

    memcpy(line, queue->lines[queue->head], len);
    queue->head = (queue->head + 1) % QUEUE_SLOTS;
    queue->count--;
    async_mutex_unlock(&queue->lock);

    slow_write(line, len);

    async_mutex_lock(&queue->lock);

    if (queue->count == 0) {
      async_condition_signal(&queue->drained);
    }

    async_mutex_unlock(&queue->lock);
  }

  return WORKER_RET_VALUE;
}

// The writer. It copies and returns; it never touches the socket.
static size_t async_sink_write(void *user_data, const Logcie_Log *log, const char *bytes, size_t len) {
  (void)log;

  Async_Sink *queue = (Async_Sink *)user_data;

  if (len > LINE_MAX) {
    len = LINE_MAX;
  }

  async_mutex_lock(&queue->lock);

  if (queue->count == QUEUE_SLOTS) {
    // Full. Drop the oldest and count it, so a burst costs old lines rather
    // than blocking the thread that is trying to log.
    queue->head = (queue->head + 1) % QUEUE_SLOTS;
    queue->count--;
    queue->dropped++;
  }

  size_t tail = (queue->head + queue->count) % QUEUE_SLOTS;

  memcpy(queue->lines[tail], bytes, len);
  queue->len[tail] = len;
  queue->count++;

  async_condition_signal(&queue->filled);
  async_mutex_unlock(&queue->lock);
  return len;
}

// The flush. logcie_flush() calls this, so waiting here is what makes
// logcie_flush() mean "everything is written".
static void async_sink_flush(void *user_data) {
  Async_Sink *queue = (Async_Sink *)user_data;

  async_mutex_lock(&queue->lock);

  while (queue->count > 0) {
    async_condition_signal(&queue->filled);
    async_condition_wait(&queue->drained, &queue->lock);
  }

  async_mutex_unlock(&queue->lock);
  fflush(stdout);
}

static int async_sink_start(Async_Sink *queue) {
  memset(queue, 0, sizeof(*queue));
  queue->running = 1;
  async_mutex_init(&queue->lock);
  async_condition_init(&queue->filled);
  async_condition_init(&queue->drained);
  return async_thread_create(&queue->thread, async_sink_main, queue);
}

static void async_sink_stop(Async_Sink *queue) {
  async_mutex_lock(&queue->lock);
  queue->running = 0;
  async_condition_signal(&queue->filled);
  async_mutex_unlock(&queue->lock);

  async_thread_join(queue->thread);
  async_condition_destroy(&queue->drained);
  async_condition_destroy(&queue->filled);
  async_mutex_destroy(&queue->lock);
}

static Async_Sink queue;

static Logcie_Sink slow_sink = {
  .formatter = {logcie_token_formatter, "[$L] ($M:$T) $m"},
  .writer    = {async_sink_write, async_sink_flush, &queue},
  .filter    = {NULL, NULL},
};

int main(void) {
  if (!async_sink_start(&queue)) {
    LOGCIE_FATAL("could not start async sink thread");
    return 1;
  }

  logcie_remove_all_sinks();
  logcie_add_sink(&slow_sink);

  for (int i = 0; i < 20; i++) {
    LOGCIE_INFO("line %d", i);
  }

  // Returns as soon as the queue drains, not when each line was written.
  logcie_flush();
  LOGCIE_INFO("%zu line(s) dropped", queue.dropped);

  // Remove the sink before the queue it points at goes away.
  logcie_flush();
  logcie_remove_sink(&slow_sink);
  async_sink_stop(&queue);
  return 0;
}
