/* Standard output through one buffer of ours, written to descriptor 1 in large pieces (at once on a terminal), so a
 * print costs a copy rather than the C library's stream locks. The buffer is flushed at exit, before standard error
 * and before the scheduler blocks. Output of a task under a test capture goes to that capture's buffer instead. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */
#include "runtime/io/stdout.h"

#include <errno.h>
#include <stdatomic.h>
#include <uv.h>

#include "base/list.h"
#include "runtime/core/fault_kept.h"
#include "runtime/core/task.h"
#include "runtime/sys/spin.h"
#include "runtime/sys/sys.h"

MS_LIST_DEFINE(ByteBuffer, byte_buffer, uint8_t)

typedef struct Capture {
  uint64_t id;
  ByteBuffer text;
} Capture;

MS_LIST_DEFINE(CaptureList, capture_list, Capture)

static struct {
  uv_mutex_t lock;
  CaptureList list;
} captures;

static _Atomic int32_t first_error; /* the code of the first write that failed; 0: none */
static atomic_uint_fast64_t next_capture = 1;

static void buffer_append(ByteBuffer *buffer, MsSpan data) {
  if (data.len > 0) {
    __builtin_memcpy(byte_buffer_extend(buffer, data.len), data.ptr, data.len);
  }
}

/* Remembers a failed write of standard output, unless the reader went away (which the program does not report). */
static void note_failure(int code) {
  if (code != 0 && code != EPIPE) {
    int32_t none = 0;
    (void)atomic_compare_exchange_strong_explicit(&first_error, &none, code, memory_order_relaxed, memory_order_relaxed);
  }
}

enum { OUT_BUFFER = 1 << 16 };

/* A print copies into `out_buffer` under `out_spin` (a few loads and stores). Writing it out takes `out_io` first,
 * so one thread at a time sleeps in the system call while the others keep filling the buffer; the bytes leave
 * through `out_staging` in the order they were copied in. `out_pending` counts buffered plus in-flight writes so
 * `ms_stdout_flush` returns without locking when nothing is pending. */
static MsSpin out_spin = MS_SPIN_INIT;
static uv_mutex_t out_io;
static uv_once_t out_once = UV_ONCE_INIT;
static atomic_bool out_ready;
static bool out_terminal; /* written at once, as a person is waiting for it */
static uint8_t out_buffer[OUT_BUFFER];
static size_t out_length; /* bytes of out_buffer not yet written; guarded by out_spin */
static _Atomic size_t out_pending;
static uint8_t out_staging[OUT_BUFFER];

static void out_init(void) {
  (void)uv_mutex_init(&out_io);
  (void)uv_mutex_init(&captures.lock);
  out_terminal = uv_guess_handle(1) == UV_TTY;
  atomic_store_explicit(&out_ready, true, memory_order_release);
}

static inline void out_ensure_ready(void) {
  if (!atomic_load_explicit(&out_ready, memory_order_acquire)) {
    uv_once(&out_once, out_init);
  }
}

/* Writes out what the buffer holds. The caller holds out_io. */
static void out_drain_locked(void) {
  ms_spin_lock(&out_spin);
  const size_t length = out_length;
  __builtin_memcpy(out_staging, out_buffer, length);
  out_length = 0;
  ms_spin_unlock(&out_spin);
  if (length > 0) {
    note_failure(ms_sys_stdout_write(ms_span_of(out_staging, length)));
    atomic_fetch_sub_explicit(&out_pending, length, memory_order_release);
  }
}

static void out_drain(void) {
  if (atomic_load_explicit(&out_pending, memory_order_acquire) == 0) {
    return;
  }
  out_ensure_ready();
  uv_mutex_lock(&out_io);
  out_drain_locked();
  uv_mutex_unlock(&out_io);
}

/* `bytes` then `tail`, larger than the buffer or on a terminal: everything before them goes out first, then they
 * follow. */
static void out_write_through(MsSpan bytes, MsSpan tail) {
  atomic_fetch_add_explicit(&out_pending, 1, memory_order_relaxed);
  uv_mutex_lock(&out_io);
  out_drain_locked();
  note_failure(ms_sys_stdout_write(bytes));
  note_failure(ms_sys_stdout_write(tail));
  atomic_fetch_sub_explicit(&out_pending, 1, memory_order_release);
  uv_mutex_unlock(&out_io);
}

/* `bytes` then `tail` with nothing between them from another thread. */
static void write_out(MsSpan bytes, MsSpan tail) {
  out_ensure_ready();
  const size_t length = bytes.len + tail.len;
  if (length >= OUT_BUFFER || out_terminal) {
    out_write_through(bytes, tail);
    return;
  }
  if (length == 0) {
    return;
  }
  for (;;) {
    ms_spin_lock(&out_spin);
    if (length <= OUT_BUFFER - out_length) {
      if (bytes.len > 0) {
        __builtin_memcpy(out_buffer + out_length, bytes.ptr, bytes.len);
      }
      if (tail.len > 0) {
        __builtin_memcpy(out_buffer + out_length + bytes.len, tail.ptr, tail.len);
      }
      out_length += length;
      atomic_fetch_add_explicit(&out_pending, length, memory_order_release);
      ms_spin_unlock(&out_spin);
      break;
    }
    ms_spin_unlock(&out_spin);
    out_drain(); /* full: make room */
  }
}

int32_t ms_stdout_error(void) { return atomic_load_explicit(&first_error, memory_order_relaxed); }

void ms_stdout_flush(void) { out_drain(); }

void ms_stdout_release(void) {
  ms_stdout_flush();
  if (atomic_load_explicit(&out_ready, memory_order_acquire)) {
    uv_mutex_lock(&captures.lock);
    for (size_t i = 0; i < captures.list.len; i++) {
      byte_buffer_free(&captures.list.ptr[i].text);
    }
    capture_list_free(&captures.list);
    uv_mutex_unlock(&captures.lock);
  }
  ms_test_release_faults();
}

/* Appends to capture `id`; false when it has ended (the output then goes to standard output). */
static bool capture_append(uint64_t id, MsSpan data, MsSpan tail) {
  out_ensure_ready();
  bool found = false;
  uv_mutex_lock(&captures.lock);
  for (size_t i = 0; i < captures.list.len && !found; i++) {
    Capture *capture = &captures.list.ptr[i];
    if (capture->id == id) {
      buffer_append(&capture->text, data);
      buffer_append(&capture->text, tail);
      found = true;
    }
  }
  uv_mutex_unlock(&captures.lock);
  return found;
}

/* Appends `data` to the running task's capture, or to standard output. */
static void ms_stdout_write(MsSpan data, MsSpan tail) {
  const uint64_t capture = ms_task_capture();
  if (capture != 0 && capture_append(capture, data, tail)) {
    return;
  }
  write_out(data, tail);
}

void msrt_io_write_stdout(const MsString *text) { ms_stdout_write(ms_string_span(text), (MsSpan){0}); }

void msrt_io_write_stdout_end(const MsString *text, const MsString *end) {
  ms_stdout_write(ms_string_span(text), ms_string_span(end));
}

void msrt_io_write_stderr(const MsString *text) {
  ms_stdout_flush();
  ms_sys_stderr_write(ms_string_span(text));
}

void msrt_io_write_bytes_stdout(const MsList *bytes) { ms_stdout_write(ms_span_of(bytes->ptr, bytes->len), (MsSpan){0}); }

void msrt_io_write_bytes_stderr(const MsList *bytes) {
  ms_stdout_flush();
  ms_sys_stderr_write(ms_span_of(bytes->ptr, bytes->len));
}

int64_t msrt_test_capture_new(void) {
  out_ensure_ready();
  const uint64_t id = atomic_fetch_add_explicit(&next_capture, 1, memory_order_relaxed);
  uv_mutex_lock(&captures.lock);
  capture_list_push(&captures.list, (Capture){.id = id});
  uv_mutex_unlock(&captures.lock);
  return (int64_t)id;
}

void msrt_test_capture_set(int64_t id) { ms_task_set_capture((uint64_t)id); }

int64_t msrt_test_capture_current(void) { return (int64_t)ms_task_capture(); }

/* Returns and clears what capture `id` has collected. */
void msrt_test_capture_take(int64_t id, MsString *out_text) {
  out_ensure_ready();
  ByteBuffer taken = {0};
  uv_mutex_lock(&captures.lock);
  for (size_t i = 0; i < captures.list.len; i++) {
    Capture *capture = &captures.list.ptr[i];
    if (capture->id == (uint64_t)id) {
      taken = capture->text;
      capture->text = (ByteBuffer){0};
      break;
    }
  }
  uv_mutex_unlock(&captures.lock);
  *out_text = ms_string_from_span(ms_span_of(taken.ptr, taken.len));
  byte_buffer_free(&taken);
}

/* Ends capture `id`; later output of its tasks goes to standard output. */
void msrt_test_capture_free(int64_t id) {
  out_ensure_ready();
  ms_test_drop_fault((uint64_t)id);
  uv_mutex_lock(&captures.lock);
  for (size_t i = 0; i < captures.list.len; i++) {
    if (captures.list.ptr[i].id == (uint64_t)id) {
      byte_buffer_free(&captures.list.ptr[i].text);
      captures.list.ptr[i] = captures.list.ptr[--captures.list.len];
      break;
    }
  }
  uv_mutex_unlock(&captures.lock);
}
