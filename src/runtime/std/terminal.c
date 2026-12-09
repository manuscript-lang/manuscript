/* runtime/std/terminal.c: unified libuv raw-terminal wrapper and pool read wait for @std/cli/terminal. */
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
#include <signal.h>
#include <stdatomic.h>
#include <uv.h>
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/strbuild.h"
#include "runtime/core/fault.h"
#include "runtime/core/task.h"
#include "runtime/entry/entry.h"
#include "runtime/io/io.h"
#include "runtime/std/fail.h"
#include "runtime/sys/sys.h"

enum {
  WRITE_RETRY_NS = 1000000,
  READ_CAP = 4096,
  QUICK_MS = 40,
  P_LOOP = 1u << 0,
  P_IN = 1u << 1,
  P_OUT = 1u << 2,
  P_WAKE = 1u << 3,
  P_SIG = 1u << 4,
  P_RAW = 1u << 5
};
typedef struct {
  int64_t columns, rows;
} MsTerminalSize;
_Static_assert(sizeof(MsTerminalSize) == 16, "NativeTerminalSize layout");
typedef struct {
  _Atomic uint32_t refs, handles;
  _Atomic bool closed, abandoned;
  uint32_t parts;
  bool in_nb, out_nb;
  uv_mutex_t read_lock;
  uv_loop_t loop;
  uv_tty_t input, output;
  uv_async_t wake;
  uv_signal_t resize;
  MsStrBuild restore;
} MsTerminal;
typedef struct {
  MsObj header;
  MsTerminal *term;
} MsTerminalHandle;
typedef struct {
  MsTerminal *term;
  bool quick, ended;
  uv_timer_t timer;
  uint8_t buf[READ_CAP];
  size_t len;
} ReadWait;
static _Atomic(MsTerminal *) active_term = NULL;
static atomic_flag exit_reg = ATOMIC_FLAG_INIT;

int64_t msstd_terminal_tty_bits(void);
uint8_t msstd_terminal_size(MsTerminalSize *out);
uint8_t msstd_terminal_raw_mode(MsObj **out, MsString *err);
MsObj *msstd_terminal_raw_terminal_share(const MsObj *handle);
void msstd_terminal_raw_terminal_close(const MsObj *handle);
void msstd_terminal_raw_terminal_set_restore(const MsObj *handle, const MsString *text);
uint8_t msstd_terminal_raw_terminal_size(const MsObj *handle, MsTerminalSize *out);
uint8_t msstd_terminal_raw_terminal_write(const MsObj *handle, const MsString *text, MsString *err);
uint8_t msstd_terminal_raw_terminal_read_bytes(const MsObj *handle, uint8_t quick, MsBytes *out);

static bool is_tty(int fd) { return uv_guess_handle(fd) == UV_TTY; }
static bool fd_nb(int fd) {
  bool on = false;
  return ms_sys_fd_get_nonblocking(fd, &on) && on;
}
int64_t msstd_terminal_tty_bits(void) { return (is_tty(0) ? 1 : 0) | (is_tty(1) ? 2 : 0) | (is_tty(2) ? 4 : 0); }
uint8_t msstd_terminal_size(MsTerminalSize *out) {
  *out = (MsTerminalSize){0};
  if (!is_tty(1)) return MS_STATUS_NOT_TERMINAL;
  uv_loop_t loop;
  if (uv_loop_init(&loop) < 0) return MS_STATUS_UNSUPPORTED;
  const bool was_nb = fd_nb(1);
  uv_tty_t tty;
  int cols = 0, rows = 0;
  bool ok = false;
  if (uv_tty_init(&loop, &tty, 1, 0) == 0) {
    ok = uv_tty_get_winsize(&tty, &cols, &rows) == 0;
    uv_close((uv_handle_t *)&tty, NULL);
    (void)uv_run(&loop, UV_RUN_NOWAIT);
  }
  (void)ms_sys_fd_set_nonblocking(1, was_nb);
  (void)uv_loop_close(&loop);
  if (!ok) return MS_STATUS_UNSUPPORTED;
  *out = (MsTerminalSize){cols, rows};
  return MS_STATUS_OK;
}
static bool write_all(MsTerminal *t, MsSpan data, bool park) {
  if ((t->parts & P_OUT) == 0) return false;
  ms_stdout_flush();
  for (size_t off = 0; off < data.len;) {
    const size_t rem = data.len - off;
    uv_buf_t buf =
        uv_buf_init((char *)(uintptr_t)(data.ptr + off), rem > (size_t)INT32_MAX ? (unsigned)INT32_MAX : (unsigned)rem);
    const int n = uv_try_write((uv_stream_t *)&t->output, &buf, 1);
    if (n > 0)
      off += (size_t)n;
    else if (n == UV_EAGAIN && (!park ? (uv_sleep(1), true) : (ms_task_sleep(WRITE_RETRY_NS) & MS_WAIT_CANCELLED) == 0))
      continue;
    else
      return false;
  }
  return true;
}
static void term_close(MsTerminal *t, bool park) {
  if (atomic_exchange(&t->closed, true)) return;
  if ((t->parts & P_WAKE) != 0) (void)uv_async_send(&t->wake);
  (void)write_all(t, ms_strbuild_span(&t->restore), park);
  if ((t->parts & P_RAW) != 0) (void)uv_tty_set_mode(&t->input, UV_TTY_MODE_NORMAL);
  MsTerminal *self = t;
  (void)atomic_compare_exchange_strong(&active_term, &self, NULL);
}
static void term_release(MsTerminal *t) {
  if (atomic_fetch_sub(&t->refs, 1) != 1) return;
  term_close(t, false);
  if ((t->parts & P_SIG) != 0) {
    uv_signal_stop(&t->resize);
    uv_close((uv_handle_t *)&t->resize, NULL);
  }
  if ((t->parts & P_WAKE) != 0) uv_close((uv_handle_t *)&t->wake, NULL);
  if ((t->parts & P_IN) != 0) uv_close((uv_handle_t *)&t->input, NULL);
  if ((t->parts & P_OUT) != 0) uv_close((uv_handle_t *)&t->output, NULL);
  if ((t->parts & P_LOOP) != 0) {
    (void)uv_run(&t->loop, UV_RUN_NOWAIT);
    (void)uv_loop_close(&t->loop);
  }
  (void)ms_sys_fd_set_nonblocking(0, t->in_nb);
  (void)ms_sys_fd_set_nonblocking(1, t->out_nb);
  ms_strbuild_free(&t->restore);
  uv_mutex_destroy(&t->read_lock);
  ms_free(t);
}
static void restore_at_exit(void) {
  MsTerminal *t = atomic_load(&active_term);
  if (t != NULL) term_close(t, false);
}
static void on_wake(uv_async_t *h) { uv_stop(h->loop); }
static void on_resize(uv_signal_t *h, int sig) {
  (void)sig;
  uv_stop(h->loop);
}
static void on_timeout(uv_timer_t *t) { uv_stop(t->loop); }
static void handle_drop(MsObj *o) {
  MsTerminalHandle *h = (MsTerminalHandle *)o;
  MsTerminal *t = h->term;
  ms_free(h);
  if (atomic_fetch_sub(&t->handles, 1) == 1) term_close(t, true);
  term_release(t);
}
static MsObj *new_handle(MsTerminal *t) {
  MsTerminalHandle *h = ms_alloc_zeroed(sizeof *h);
  atomic_fetch_add(&t->handles, 1);
  h->header.drop = handle_drop;
  h->term = t;
  return &h->header;
}

uint8_t msstd_terminal_raw_mode(MsObj **out, MsString *err) {
  *err = ms_string_empty();
  if (!is_tty(0) || !is_tty(1)) return MS_STATUS_NOT_TERMINAL;
  if (atomic_load(&active_term) != NULL) return MS_STATUS_BUSY;
  MsTerminal *t = ms_alloc_zeroed(sizeof *t);
  atomic_init(&t->refs, 1);
  atomic_init(&t->handles, 0);
  atomic_init(&t->closed, false);
  t->restore = ms_strbuild_new();
  if (uv_mutex_init(&t->read_lock) < 0) {
    ms_free(t);
    *err = ms_string_from_span(ms_span_of_text("cannot enter raw mode"));
    return MS_STATUS_FAILED;
  }
  t->in_nb = fd_nb(0);
  t->out_nb = fd_nb(1);
  int rc = uv_loop_init(&t->loop);
  if (rc >= 0) {
    t->parts |= P_LOOP;
    rc = uv_tty_init(&t->loop, &t->input, 0, 1);
  }
  if (rc >= 0) {
    t->parts |= P_IN;
    rc = uv_tty_init(&t->loop, &t->output, 1, 0);
  }
  if (rc >= 0) {
    t->parts |= P_OUT;
    rc = uv_async_init(&t->loop, &t->wake, on_wake);
  }
  if (rc >= 0) {
    t->parts |= P_WAKE;
    rc = uv_signal_init(&t->loop, &t->resize);
  }
  if (rc >= 0) {
    t->parts |= P_SIG;
    rc = uv_signal_start(&t->resize, on_resize, SIGWINCH);
  }
  if (rc >= 0) rc = uv_tty_set_mode(&t->input, UV_TTY_MODE_RAW);
  if (rc < 0) {
    term_release(t);
    *err = ms_string_from_span(ms_span_of_text("cannot enter raw mode"));
    return MS_STATUS_FAILED;
  }
  t->parts |= P_RAW;
  MsTerminal *exp = NULL;
  if (!atomic_compare_exchange_strong(&active_term, &exp, t)) {
    term_close(t, true);
    term_release(t);
    return MS_STATUS_BUSY;
  }
  if (!atomic_flag_test_and_set(&exit_reg)) msrt_process_on_exit(restore_at_exit);
  *out = new_handle(t);
  return MS_STATUS_OK;
}
static MsTerminal *of(const MsObj *o) { return ((const MsTerminalHandle *)o)->term; }
MsObj *msstd_terminal_raw_terminal_share(const MsObj *h) {
  MsTerminal *t = of(h);
  atomic_fetch_add(&t->refs, 1);
  return new_handle(t);
}
void msstd_terminal_raw_terminal_close(const MsObj *h) { term_close(of(h), true); }
void msstd_terminal_raw_terminal_set_restore(const MsObj *h, const MsString *text) {
  MsTerminal *t = of(h);
  ms_strbuild_clear(&t->restore);
  ms_strbuild_append(&t->restore, ms_string_span(text));
}
uint8_t msstd_terminal_raw_terminal_size(const MsObj *h, MsTerminalSize *out) {
  *out = (MsTerminalSize){0};
  if (ms_fail_cancel_requested()) {
    ms_cancel_deliver();
    return MS_STATUS_CANCELLED;
  }
  MsTerminal *t = of(h);
  if (atomic_load(&t->closed)) return MS_STATUS_CLOSED;
  int cols = 0, rows = 0;
  if (uv_tty_get_winsize(&t->output, &cols, &rows) != 0 && uv_tty_get_winsize(&t->input, &cols, &rows) != 0)
    return MS_STATUS_NOT_TERMINAL;
  *out = (MsTerminalSize){cols, rows};
  return MS_STATUS_OK;
}
uint8_t msstd_terminal_raw_terminal_write(const MsObj *h, const MsString *text, MsString *err) {
  *err = ms_string_empty();
  if (ms_fail_cancel_requested()) {
    ms_cancel_deliver();
    return MS_STATUS_CANCELLED;
  }
  MsTerminal *t = of(h);
  if (atomic_load(&t->closed)) return MS_STATUS_CLOSED;
  if (write_all(t, ms_string_span(text), true)) return MS_STATUS_OK;
  if (ms_fail_cancel_requested()) {
    ms_cancel_deliver();
    return MS_STATUS_CANCELLED;
  }
  *err = ms_string_from_span(ms_span_of_text("cannot write to the terminal"));
  return MS_STATUS_FAILED;
}
static void on_alloc(uv_handle_t *h, size_t n, uv_buf_t *b) {
  ReadWait *w = h->data;
  (void)n;
  *b = atomic_load(&w->term->abandoned) ? uv_buf_init(NULL, 0) : uv_buf_init((char *)w->buf, READ_CAP);
}
static void on_read(uv_stream_t *s, ssize_t n, const uv_buf_t *b) {
  ReadWait *w = s->data;
  (void)b;
  if (n == 0) return;
  if (n > 0)
    w->len = (size_t)n;
  else if (n != UV_ENOBUFS)
    w->ended = true;
  (void)uv_read_stop(s);
  uv_stop(s->loop);
}
static void read_run(void *p) {
  ReadWait *w = p;
  MsTerminal *t = w->term;
  uv_mutex_lock(&t->read_lock);
  if (atomic_load(&t->closed)) {
    w->ended = true;
    uv_mutex_unlock(&t->read_lock);
    return;
  }
  atomic_store(&t->abandoned, false);
  t->input.data = w;
  (void)uv_timer_init(&t->loop, &w->timer);
  if (w->quick) (void)uv_timer_start(&w->timer, on_timeout, QUICK_MS, 0);
  if (uv_read_start((uv_stream_t *)&t->input, on_alloc, on_read) < 0)
    w->ended = true;
  else {
    (void)uv_run(&t->loop, UV_RUN_DEFAULT);
    (void)uv_read_stop((uv_stream_t *)&t->input);
  }
  uv_timer_stop(&w->timer);
  uv_close((uv_handle_t *)&w->timer, NULL);
  (void)uv_run(&t->loop, UV_RUN_NOWAIT);
  uv_mutex_unlock(&t->read_lock);
}
static void read_free(void *p) {
  ReadWait *w = p;
  term_release(w->term);
  ms_free(w);
}
uint8_t msstd_terminal_raw_terminal_read_bytes(const MsObj *h, uint8_t quick, MsBytes *out) {
  *out = (MsBytes){0};
  if (ms_fail_cancel_requested()) {
    ms_cancel_deliver();
    return MS_STATUS_CANCELLED;
  }
  MsTerminal *t = of(h);
  if (atomic_load(&t->closed)) return MS_STATUS_CLOSED;
  ReadWait *w = ms_alloc_zeroed(sizeof *w);
  atomic_fetch_add(&t->refs, 1);
  w->term = t;
  w->quick = quick != 0;
  const MsPoolWait outcome = ms_pool_run(read_run, read_free, w, -1);
  if (outcome != MS_POOL_DONE) {
    atomic_store(&t->abandoned, true);
    (void)uv_async_send(&t->wake);
    if (outcome == MS_POOL_TIMED_OUT) return MS_STATUS_TIMED_OUT;
    ms_cancel_deliver();
    return MS_STATUS_CANCELLED;
  }
  uint8_t st = MS_STATUS_OK;
  if (w->len == 0)
    st = (w->ended || atomic_load(&t->closed)) ? MS_STATUS_CLOSED
                                               : (ms_task_read_limit_passed() ? MS_STATUS_TIMED_OUT : MS_STATUS_NONE);
  else
    *out = ms_bytes_from_span(ms_span_of(w->buf, w->len));
  read_free(w);
  if (ms_fail_cancel_requested()) {
    ms_bytes_free(out);
    *out = (MsBytes){0};
    ms_cancel_deliver();
    return MS_STATUS_CANCELLED;
  }
  return st;
}
