/* runtime/std/proc.c: child processes (run, spawn, replace) and signal watchers. */
#define _POSIX_C_SOURCE 200809L
#include <stdatomic.h>
#include <uv.h>
#include "abi/status.h"
#include "base/cstr.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/file.h"
#include "base/list.h"
#include "base/strbuild.h"
#include "base/string.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/std/fail.h"
#include "runtime/std/fs_shared.h"
#include "runtime/sys/process.h"
#include "runtime/sys/sys.h"

enum { SAMPLE_MS = 20, CHUNK = 64 * 1024, DELAY_MS = 1000, MAX_CAP = 1048576, DEF_CAP = 128 };
#ifdef _WIN32
enum { SPAWN_PIPE_FLAGS = 0 };
#else
enum { SPAWN_PIPE_FLAGS = UV_NONBLOCK_PIPE };
#endif
MS_LIST_DEFINE(ByteBuf, byte_buf, uint8_t)
typedef struct {
  int64_t exit_code;
  MsBytes out, err;
  int64_t max_resident_bytes;
} MsCommandOut;
typedef struct MsRun {
  uv_pipe_t pipes[3];
  bool open[3], overflow, timed_out, kept_open;
  uv_write_t write;
  uv_timer_t deadline, delay;
  uint8_t *input;
  size_t input_len;
  ByteBuf output[2];
  int64_t remaining, timeout_ns;
} MsRun;
typedef struct {
  uv_mutex_t lock;
  uv_loop_t loop;
  uv_process_t process;
  uv_timer_t sampler;
  uv_thread_t thread;
  MsSysGroup *group;
  MsRun *run;
  _Atomic(uint64_t) token;
  int64_t pid, code, max_resident;
  int descriptors[3];
  bool exited, finished, stopped, loop_ready, started;
} MsChild;
typedef struct {
  MsSysSignals *observer;
  uint8_t *queue;
  size_t capacity, head, count;
  bool closed;
  _Atomic(uint64_t) parked;
} MsSignalWatcher;

static const MsString *str_at(const MsList *l, size_t i) { return (const MsString *)(const void *)l->ptr + i; }
static char **cvec(const MsList *list, const MsString *head) {
  const size_t n = list->len + (head != NULL ? 1 : 0);
  char **v = ms_alloc_zeroed((n + 1) * sizeof(char *));
  size_t k = 0;
  if (head != NULL) v[k++] = ms_cstr_from_span(ms_string_span(head));
  for (size_t i = 0; i < list->len; i++) v[k++] = ms_cstr_from_span(ms_string_span(str_at(list, i)));
  return v;
}
static void free_cvec(char **v) {
  for (size_t i = 0; v != NULL && v[i] != NULL; i++) ms_free(v[i]);
  ms_free(v);
}
static void start_fail(MsFail *f, int rc, const char *verb, const char *prog) {
  if (rc == UV_ENOENT || rc == UV_ENOTDIR)
    ms_fail_status(f, MS_STATUS_NOT_FOUND);
  else if (rc == UV_EACCES || rc == UV_EPERM)
    ms_fail_status(f, MS_STATUS_PERMISSION_DENIED);
  else {
    MsStrBuild b = ms_strbuild_new();
    ms_strbuild_append_text(&b, verb);
    ms_strbuild_append_text(&b, prog);
    ms_strbuild_append_text(&b, ": ");
    ms_strbuild_append_text(&b, uv_strerror(rc));
    ms_fail_free(f);
    f->status = MS_STATUS_FAILED;
    f->message = ms_strbuild_finish(&b);
  }
}
static void child_kill_group(MsChild *c) {
  if (c->group != NULL) ms_sys_group_kill(c->group);
}
static void child_sig(MsChild *c, bool force) {
  uv_mutex_lock(&c->lock);
  if (!c->exited && c->started) ms_sys_group_signal(c->group, force);
  uv_mutex_unlock(&c->lock);
}
static void child_join(MsChild *c) {
  if (c->loop_ready && c->started) {
    uv_thread_join(&c->thread);
    c->started = false;
  }
}
static void close_fd(int fd) {
  if (fd >= 0) (void)ms_file_close_fd(fd);
}
static void free_run(MsRun *r) {
  if (r != NULL) {
    byte_buf_free(&r->output[0]);
    byte_buf_free(&r->output[1]);
    ms_free(r->input);
    ms_free(r);
  }
}
void ms_process_subprocess_free(void *obj) {
  if (obj == NULL) return;
  MsChild *c = (MsChild *)obj;
  child_kill_group(c);
  child_sig(c, true);
  child_join(c);
  for (int i = 0; i < 3; i++) close_fd(c->descriptors[i]);
  free_run(c->run);
  if (c->loop_ready) {
    (void)uv_run(&c->loop, UV_RUN_NOWAIT);
    (void)uv_loop_close(&c->loop);
  }
  uv_mutex_destroy(&c->lock);
  if (c->group != NULL) ms_sys_group_free(c->group);
  ms_free(c);
}
static void close_once(uv_handle_t *h) {
  if (!uv_is_closing(h)) uv_close(h, NULL);
}
static void close_pipe(MsRun *r, int s) {
  if (r->open[s]) {
    r->open[s] = false;
    close_once((uv_handle_t *)&r->pipes[s]);
  }
}
static void on_delay(uv_timer_t *t) {
  MsChild *c = t->data;
  c->run->kept_open = true;
  close_once((uv_handle_t *)&c->run->deadline);
  close_once((uv_handle_t *)&c->run->delay);
  for (int s = 0; s < 3; s++) close_pipe(c->run, s);
  ms_wake_slot_wake(&c->token);
}
static void on_deadline(uv_timer_t *t) {
  MsChild *c = t->data;
  c->run->timed_out = true;
  child_kill_group(c);
}
static void child_progress(MsChild *c) {
  uv_mutex_lock(&c->lock);
  const bool exited = c->exited;
  uv_mutex_unlock(&c->lock);
  if (exited) {
    if (!uv_is_closing((uv_handle_t *)&c->sampler)) uv_close((uv_handle_t *)&c->sampler, NULL);
    MsRun *r = c->run;
    if (r != NULL) {
      if (!r->open[1] && !r->open[2]) {
        close_once((uv_handle_t *)&r->deadline);
        close_once((uv_handle_t *)&r->delay);
        for (int s = 0; s < 3; s++) close_pipe(r, s);
      } else if (!uv_is_active((uv_handle_t *)&r->delay) && !uv_is_closing((uv_handle_t *)&r->delay))
        uv_timer_start(&r->delay, on_delay, DELAY_MS, 0);
    }
  }
  ms_wake_slot_wake(&c->token);
}
static void sample_rss(uv_timer_t *t) {
  MsChild *c = t->data;
  const int64_t p = ms_sys_group_peak_resident(c->group, false);
  uv_mutex_lock(&c->lock);
  if (p > c->max_resident) c->max_resident = p;
  uv_mutex_unlock(&c->lock);
}
static void on_alloc(uv_handle_t *h, size_t n, uv_buf_t *b) {
  (void)h;
  (void)n;
  *b = uv_buf_init(ms_alloc(CHUNK), CHUNK);
}
static void on_written(uv_write_t *w, int st) {
  (void)st;
  close_pipe(((MsChild *)w->data)->run, 0);
}
static void on_read(uv_stream_t *s, ssize_t n, const uv_buf_t *b) {
  MsChild *c = s->data;
  MsRun *r = c->run;
  const int which = s == (uv_stream_t *)&r->pipes[2] ? 2 : 1;
  if (n > 0) {
    const size_t acc = (int64_t)n > r->remaining ? (size_t)r->remaining : (size_t)n;
    __builtin_memcpy(byte_buf_extend(&r->output[which - 1], acc), b->base, acc);
    r->remaining -= (int64_t)acc;
    if (acc != (size_t)n) {
      r->overflow = true;
      child_kill_group(c);
      uv_read_stop(s);
    }
  } else if (n < 0)
    close_pipe(r, which);
  ms_free(b->base);
  if (n < 0 || r->overflow) child_progress(c);
}
static void on_exit(uv_process_t *p, int64_t status, int sig) {
  MsChild *c = p->data;
  uv_mutex_lock(&c->lock);
  c->exited = true;
  c->code = ms_sys_group_exit_code(c->group, status, sig);
  const int64_t peak = ms_sys_group_peak_resident(c->group, true);
  if (peak > c->max_resident) c->max_resident = peak;
  uv_mutex_unlock(&c->lock);
  uv_close((uv_handle_t *)p, NULL);
  child_progress(c);
}
static void loop_thread(void *p) {
  MsChild *c = p;
  (void)uv_run(&c->loop, UV_RUN_DEFAULT);
  uv_mutex_lock(&c->lock);
  c->finished = true;
  uv_mutex_unlock(&c->lock);
  ms_wake_slot_wake(&c->token);
}
static MsChild *spawn_child(const MsString *prog, const MsList *args, uint8_t has_cwd, const MsString *cwd,
                            uint8_t has_env, const MsList *env_pairs, const int64_t modes[3], int pipe_flags,
                            int parent[3], MsRun *run, MsFail *fail) {
  MsChild *c = ms_alloc_zeroed(sizeof *c);
  c->run = run;
  for (int i = 0; i < 3; i++) {
    c->descriptors[i] = -1;
    parent[i] = -1;
  }
  const bool locked = uv_mutex_init(&c->lock) == 0;
  if (!locked || uv_loop_init(&c->loop) != 0) {
    if (locked) uv_mutex_destroy(&c->lock);
    free_run(run);
    ms_free(c);
    ms_fail_text(fail, "cannot start the process");
    return NULL;
  }
  c->loop_ready = true;
  MsStackCStr p_buf, d_buf;
  const char *p = ms_stack_cstr_init(&p_buf, ms_string_span(prog));
  const char *d = has_cwd ? ms_stack_cstr_init(&d_buf, ms_string_span(cwd)) : NULL;
  char **av = cvec(args, prog), **ev = has_env ? cvec(env_pairs, NULL) : NULL;
  uv_stdio_container_t stdio[3];
  int theirs[3] = {-1, -1, -1};
  int err = 0;
  for (int s = 0; s < 3 && err == 0; s++) {
    stdio[s] =
        (uv_stdio_container_t){.flags = modes[s] == 1 ? UV_INHERIT_FD : UV_IGNORE, .data.fd = modes[s] == 1 ? s : 0};
    if (modes[s] == 0) {
      int ends[2];
      if (uv_pipe(ends, s == 0 ? 0 : pipe_flags, s == 0 ? pipe_flags : 0) != 0)
        err = UV_EINVAL;
      else {
        parent[s] = ends[s == 0 ? 1 : 0];
        theirs[s] = ends[s == 0 ? 0 : 1];
        stdio[s] = (uv_stdio_container_t){.flags = UV_INHERIT_FD, .data.fd = theirs[s]};
      }
    }
  }
  if (err != 0)
    ms_fail_text(fail, "system call failed");
  else {
    err = uv_spawn(&c->loop, &c->process,
                   &(uv_process_options_t){.exit_cb = on_exit,
                                           .file = p,
                                           .args = av,
                                           .env = ev,
                                           .cwd = d,
                                           .flags = UV_PROCESS_DETACHED,
                                           .stdio_count = 3,
                                           .stdio = stdio});
    if (err != 0) {
      uv_close((uv_handle_t *)&c->process, NULL);
      start_fail(fail, err, "fork/exec ", p);
    }
  }
  for (int s = 0; s < 3; s++) {
    close_fd(theirs[s]);
    if (err != 0) {
      close_fd(parent[s]);
      parent[s] = -1;
    }
  }
  ms_stack_cstr_free(&p_buf);
  if (has_cwd) ms_stack_cstr_free(&d_buf);
  free_cvec(av);
  free_cvec(ev);
  if (err != 0) {
    ms_process_subprocess_free(c);
    return NULL;
  }
  return c;
}
static bool start_loop(MsChild *c) {
  c->pid = c->process.pid;
  c->process.data = c;
#ifdef _WIN32
  void *ph = c->process.process_handle;
#else
  void *ph = NULL;
#endif
  c->group = ms_sys_group_new(c->pid, ph);
  uv_timer_init(&c->loop, &c->sampler);
  c->sampler.data = c;
  const int64_t pk = ms_sys_group_peak_resident(c->group, false);
  if (pk > c->max_resident) c->max_resident = pk;
  uv_timer_start(&c->sampler, sample_rss, SAMPLE_MS, SAMPLE_MS);
  c->started = uv_thread_create(&c->thread, loop_thread, c) == 0;
  return c->started;
}
uint8_t msstd_process_command_run_raw(const MsString *prog, const MsList *args, const MsList *input, int64_t limit,
                                      int64_t timeout_ns, uint8_t has_cwd, const MsString *cwd, uint8_t has_env,
                                      const MsList *env_pairs, MsCommandOut *out, MsErr *err) {
  MsFail fail = ms_fail_new();
  MsRun *r = ms_alloc_zeroed(sizeof *r);
  r->remaining = limit;
  r->timeout_ns = timeout_ns;
  r->input_len = input->len;
  if (input->len > 0) {
    r->input = ms_alloc(input->len);
    __builtin_memcpy(r->input, input->ptr, input->len);
  }
  int parent[3];
  const int64_t modes[3] = {0, 0, 0};
  MsChild *c = spawn_child(prog, args, has_cwd, cwd, has_env, env_pairs, modes, UV_NONBLOCK_PIPE, parent, r, &fail);
  if (c == NULL) return ms_fail_finish(&fail, err);
  bool attached = true;
  for (int s = 0; s < 3 && attached; s++) {
    r->open[s] = true;
    r->pipes[s].data = c;
    attached = uv_pipe_init(&c->loop, &r->pipes[s], 0) == 0 && uv_pipe_open(&r->pipes[s], parent[s]) == 0;
  }
  uv_timer_init(&c->loop, &r->deadline);
  uv_timer_init(&c->loop, &r->delay);
  r->deadline.data = r->delay.data = r->write.data = c;
  if (attached) {
    if (r->input_len == 0)
      close_pipe(r, 0);
    else {
      uv_buf_t b = uv_buf_init((char *)r->input, (unsigned)r->input_len);
      if (uv_write(&r->write, (uv_stream_t *)&r->pipes[0], &b, 1, on_written) != 0) close_pipe(r, 0);
    }
    uv_read_start((uv_stream_t *)&r->pipes[1], on_alloc, on_read);
    uv_read_start((uv_stream_t *)&r->pipes[2], on_alloc, on_read);
    if (r->timeout_ns >= 0) uv_timer_start(&r->deadline, on_deadline, (uint64_t)(r->timeout_ns / 1000000), 0);
  }
  if (!attached || !start_loop(c))
    ms_fail_text(&fail, "cannot start the process thread");
  else
    for (;;) {
      const uint64_t tok = ms_wake_slot_arm(&c->token);
      uv_mutex_lock(&c->lock);
      const bool fin = c->finished;
      uv_mutex_unlock(&c->lock);
      uint32_t res = 0;
      if (!fin) res = ms_token_park(tok, -1);
      ms_wake_slot_disarm(&c->token, tok);
      if (fin) {
        child_join(c);
        if (r->overflow)
          ms_fail_status(&fail, MS_STATUS_OUTPUT_LIMIT);
        else if (r->timed_out)
          ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
        else if (r->kept_open && c->code == 0)
          ms_fail_text(&fail,
                       "the command finished but a background process kept its output open; close or redirect its "
                       "output, or set a timeout");
        else {
          *out = (MsCommandOut){c->code,
                                {r->output[0].ptr, r->output[0].len, r->output[0].cap},
                                {r->output[1].ptr, r->output[1].len, r->output[1].cap},
                                c->max_resident};
          r->output[0] = r->output[1] = (ByteBuf){0};
        }
        break;
      }
      if ((res & MS_WAIT_CANCELLED) != 0) {
        child_kill_group(c);
        child_sig(c, true);
        child_join(c);
        ms_fail_text(&fail, "cancelled");
        break;
      }
    }
  ms_process_subprocess_free(c);
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_process_command_spawn_raw(const MsString *prog, const MsList *args, int64_t in_m, int64_t out_m,
                                        int64_t err_m, uint8_t has_cwd, const MsString *cwd, uint8_t has_env,
                                        const MsList *env_pairs, void **out, MsErr *err) {
  *out = NULL;
  MsFail fail = ms_fail_new();
  int parent[3];
  const int64_t modes[3] = {in_m, out_m, err_m};
  MsChild *c = spawn_child(prog, args, has_cwd, cwd, has_env, env_pairs, modes, SPAWN_PIPE_FLAGS, parent, NULL, &fail);
  if (c == NULL) return ms_fail_finish(&fail, err);
  if (start_loop(c)) {
    __builtin_memcpy(c->descriptors, parent, sizeof parent);
    *out = c;
  } else {
    c->started = false;
    for (int i = 0; i < 3; i++) close_fd(parent[i]);
    ms_fail_text(&fail, "cannot start the process thread");
    ms_process_subprocess_free(c);
  }
  return ms_fail_finish(&fail, err);
}
int64_t msstd_process_subprocess_stream_id(void *h, int64_t which) {
  if (h == NULL) return -1;
  MsChild *c = (MsChild *)h;
  const int s = which < 0 ? 0 : (which >= 3 ? 2 : (int)which);
  const int fd = c->descriptors[s];
  c->descriptors[s] = -1;
  return fd;
}
int64_t msstd_process_subprocess_max_resident(void *h) {
  if (h == NULL) return 0;
  MsChild *c = (MsChild *)h;
  uv_mutex_lock(&c->lock);
  const int64_t pk = c->exited ? c->max_resident : 0;
  uv_mutex_unlock(&c->lock);
  return pk;
}
int64_t msstd_process_subprocess_pid(void *h) { return h == NULL ? 0 : ((MsChild *)h)->pid; }
/* `which`: 0..2 stream id, 3 pid, 4 peak resident bytes (SUBPROCESS_* in internal/process/process.ms). */
int64_t msstd_process_subprocess_get(void *h, int64_t which) {
  if (which == 3) return msstd_process_subprocess_pid(h);
  return which == 4 ? msstd_process_subprocess_max_resident(h) : msstd_process_subprocess_stream_id(h, which);
}
uint8_t msstd_process_subprocess_signal(void *h, int64_t sig, MsErr *err) {
  if (sig < 0 || sig >= MS_SYS_KILL_COUNT) {
    MsFail f = ms_fail_new();
    ms_fail_status(&f, MS_STATUS_INVALID_INPUT);
    return ms_fail_finish(&f, err);
  }
  if (h == NULL) return MS_STATUS_OK;
  MsChild *c = (MsChild *)h;
  int rc = 0;
  uv_mutex_lock(&c->lock);
  if (!c->exited && c->started) rc = ms_sys_group_kill_send(c->group, (MsSysKill)sig);
  uv_mutex_unlock(&c->lock);
  return ms_fail_kill(rc, err);
}
void msstd_process_subprocess_close(void *h) {
  if (h == NULL) return;
  MsChild *c = (MsChild *)h;
  if (c->stopped) return;
  c->stopped = true;
  child_sig(c, true);
  child_join(c);
  child_kill_group(c);
  for (int i = 0; i < 3; i++) {
    close_fd(c->descriptors[i]);
    c->descriptors[i] = -1;
  }
}
uint8_t msstd_process_subprocess_wait(void *h, uint8_t has_timeout, int64_t timeout_ns, int64_t *out, MsErr *err) {
  MsFail fail = ms_fail_new();
  if (h == NULL) {
    ms_fail_status(&fail, MS_STATUS_CLOSED);
    return ms_fail_finish(&fail, err);
  }
  MsChild *c = (MsChild *)h;
  if (has_timeout != 0 && timeout_ns < 0) {
    ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    return ms_fail_finish(&fail, err);
  }
  const int64_t dl = has_timeout != 0 ? (int64_t)uv_hrtime() + timeout_ns : -1;
  for (;;) {
    const uint64_t tok = ms_wake_slot_arm(&c->token);
    uv_mutex_lock(&c->lock);
    const bool exited = c->exited;
    const int64_t code = c->code;
    uv_mutex_unlock(&c->lock);
    const int64_t left = dl >= 0 ? dl - (int64_t)uv_hrtime() : -1;
    uint32_t res = 0;
    if (!exited && (dl < 0 || left > 0)) res = ms_token_park(tok, left);
    ms_wake_slot_disarm(&c->token, tok);
    if (exited) {
      *out = code;
      break;
    }
    if ((res & MS_WAIT_CANCELLED) != 0) {
      ms_fail_text(&fail, "cancelled");
      break;
    }
    if (dl >= 0 && left <= 0) {
      ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
      break;
    }
  }
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_process_replace_raw(const MsString *prog, const MsList *args, const MsList *env_pairs, MsErr *err) {
  MsFail fail = ms_fail_new();
  if (!ms_sys_process_can_exec())
    ms_fail_status(&fail, MS_STATUS_UNSUPPORTED);
  else if (args->len == 0)
    ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
  else {
    MsStackCStr p_buf;
    const char *p = ms_stack_cstr_init(&p_buf, ms_string_span(prog));
    char **av = cvec(args, NULL), **ev = cvec(env_pairs, NULL);
    const int rc = ms_sys_process_exec(p, av, ev);
    if (rc == UV_ENOTSUP)
      ms_fail_status(&fail, MS_STATUS_UNSUPPORTED);
    else
      start_fail(&fail, rc, "exec ", p);
    ms_stack_cstr_free(&p_buf);
    free_cvec(av);
    free_cvec(ev);
  }
  return ms_fail_finish(&fail, err);
}
void ms_process_signal_free(void *o) {
  if (o == NULL) return;
  MsSignalWatcher *w = (MsSignalWatcher *)o;
  if (w->observer != NULL) ms_sys_signals_destroy(w->observer);
  ms_free(w->queue);
  ms_free(w);
}
static void sig_notify(void *p) { ms_wake_slot_wake(&((MsSignalWatcher *)p)->parked); }
uint8_t msstd_process_watch_signals(const MsList *signals, uint8_t has_cap, int64_t cap, void **out, MsErr *err) {
  *out = NULL;
  const int64_t sz = has_cap != 0 ? cap : DEF_CAP;
  MsFail fail = ms_fail_new();
  if (signals->len == 0 || sz < 1 || sz > MAX_CAP) {
    ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    return ms_fail_finish(&fail, err);
  }
  uint64_t mask = 0;
  const int64_t *p = (const int64_t *)(const void *)signals->ptr;
  for (size_t i = 0; i < signals->len; i++) {
    if (!ms_sys_signal_valid(p[i])) {
      ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
      return ms_fail_finish(&fail, err);
    }
    mask |= UINT64_C(1) << (p[i] - 1);
  }
  MsSignalWatcher *w = ms_alloc_zeroed(sizeof *w);
  w->capacity = (size_t)sz;
  w->queue = ms_alloc(w->capacity);
  const int rc = ms_sys_signals_open(mask, w->capacity, sig_notify, w, &w->observer);
  if (rc == MS_SYS_SIGNALS_FULL)
    ms_fail_status(&fail, MS_STATUS_LIMIT_EXCEEDED);
  else if (rc != 0)
    ms_fail_uv(&fail, rc, "signal", ms_span_of(NULL, 0));
  if (ms_fail_failed(&fail)) {
    w->observer = NULL;
    ms_process_signal_free(w);
  } else
    *out = w;
  return ms_fail_finish(&fail, err);
}
uint8_t msstd_process_signal_next(void *o, int64_t *out, MsErr *err) {
  if (o == NULL) return MS_STATUS_CLOSED;
  MsSignalWatcher *w = (MsSignalWatcher *)o;
  for (;;) {
    if (w->closed) return MS_STATUS_CLOSED;
    uint8_t buf[256];
    size_t n = 0;
    while ((n = ms_sys_signals_take(w->observer, buf, sizeof buf)) > 0)
      for (size_t i = 0; i < n && w->count < w->capacity; i++) w->queue[(w->head + w->count++) % w->capacity] = buf[i];
    if (w->count > 0) {
      *out = w->queue[w->head];
      w->head = (w->head + 1) % w->capacity;
      w->count--;
      return MS_STATUS_OK;
    }
    MsFail f = ms_fail_new();
    if (ms_fail_poll_cancel(&f)) return ms_fail_finish(&f, err);
    if (ms_task_read_limit_passed()) {
      ms_fail_status(&f, MS_STATUS_TIMED_OUT);
      return ms_fail_finish(&f, err);
    }
    const int fd = ms_sys_signals_fd(w->observer);
    uint32_t res = 0;
    if (fd >= 0)
      res = ms_task_wait_fd(fd, MS_WAIT_READ, -1);
    else {
      const uint64_t tok = ms_wake_slot_arm(&w->parked);
      if (!w->closed && !ms_sys_signals_pending(w->observer)) res = ms_token_park(tok, -1);
      ms_wake_slot_disarm(&w->parked, tok);
    }
    if ((res & MS_WAIT_CANCELLED) != 0) {
      ms_fail_text(&f, "cancelled");
      return ms_fail_finish(&f, err);
    }
  }
}
void msstd_process_signal_close(void *o) {
  if (o == NULL) return;
  MsSignalWatcher *w = (MsSignalWatcher *)o;
  if (!w->closed) {
    w->closed = true;
    ms_sys_signals_stop(w->observer);
  }
}
static MsString fd_err_text(const char *op, int code) {
  MsStrBuild b = ms_strbuild_new();
  ms_strbuild_printf(&b, "%s: %s", op, code != 0 ? uv_strerror(code) : "accepted no bytes");
  return ms_strbuild_finish(&b);
}
int64_t msrt_fd_prep(int64_t fd, int64_t flags, int64_t *file_left) {
  *file_left = 0;
  if (fd < 0) return 0;
  int64_t res = (flags & 8) != 0 && ms_sys_fd_set_nonblocking((int)fd, true) ? 1 : 0;
  if ((flags & 1) != 0) {
    uv_fs_t r;
    if (uv_fs_fstat(NULL, &r, (uv_file)fd, NULL) == 0 && (r.statbuf.st_mode & S_IFMT) == S_IFREG) {
      res |= 2;
      *file_left = (int64_t)r.statbuf.st_size;
    }
    uv_fs_req_cleanup(&r);
  }
  return res;
}
/* Plain C ABI descriptor steps: Manuscript owns the buffers. A read answers OK with `*got` bytes, OK with none when the
 * descriptor is not ready, NONE at the end, or FAILED with text. */
uint8_t ms_fd_read_into(int64_t fd, uint8_t check_ready, uint8_t *dst, uint64_t cap, uint64_t *got, MsErr *err) {
  *got = 0;
  ms_err_set(err, ms_string_empty());
  if (fd < 0) return MS_STATUS_NONE;
  if (check_ready != 0 && !ms_sys_fd_readable_now((int)fd)) return MS_STATUS_OK;
  const int64_t r = xfer_sync((uv_file)fd, dst, (size_t)cap, false, -1);
  if (r > 0) {
    *got = (uint64_t)r;
    return MS_STATUS_OK;
  }
  if (r == 0) return MS_STATUS_NONE;
  if (r == UV_EAGAIN) return MS_STATUS_OK;
  ms_err_set(err, fd_err_text("read", (int)r));
  return MS_STATUS_FAILED;
}
/* Writes `src[start..len)`: OK with `*wrote` bytes, OK with none when the descriptor is full, or FAILED with text. */
uint8_t ms_fd_write_from(int64_t fd, const uint8_t *src, uint64_t len, uint64_t start, uint64_t *wrote, MsErr *err) {
  *wrote = 0;
  ms_err_set(err, ms_string_empty());
  if (fd < 0 || start >= len) return MS_STATUS_OK;
  const int64_t r = xfer_sync((uv_file)fd, (uint8_t *)(uintptr_t)src + start, (size_t)(len - start), true, -1);
  if (r > 0) {
    *wrote = (uint64_t)r;
    return MS_STATUS_OK;
  }
  if (r == UV_EAGAIN) return MS_STATUS_OK;
  ms_err_set(err, fd_err_text("write", r < 0 ? (int)r : 0));
  return MS_STATUS_FAILED;
}
void msrt_fd_close(int64_t fd) { close_fd((int)fd); }
uint8_t msrt_task_reads_whole(void) { return ms_task_reads_whole() ? 1 : 0; }
