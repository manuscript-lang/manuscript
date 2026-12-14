/* runtime/std/proc.c: child processes (run, spawn, replace) and signal watchers on the shared ms_service_loop. */
#define _POSIX_C_SOURCE 200809L
#include <stdatomic.h>
#include <uv.h>
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "base/desc.h"
#include "base/file.h"
#include "base/list.h"
#include "base/strbuild.h"
#include "base/string.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/io/io.h"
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
  uint8_t *read_buf;
  ByteBuf output[2];
  int64_t remaining, timeout_ns;
} MsRun;
typedef struct {
  uv_mutex_t lock;
  uv_cond_t done_cond;
  uv_process_t process;
  uv_timer_t sampler;
  MsSysGroup *group;
  MsRun *run;
  _Atomic(uint64_t) token;
  int64_t pid, code, max_resident;
  int descriptors[3];
  int open_handles;
  bool exited, finished, stopped, started;
} MsChild;
typedef struct MsSignalWatcher {
  uv_mutex_t lock;
  uv_signal_t *handles;
  size_t nhandles, active_handles;
  uint64_t mask;
  uint8_t *queue;
  size_t capacity, head, count;
  bool closed, started;
  _Atomic(uint64_t) parked;
  MsServiceOp *stop_op;
  struct MsSignalWatcher *next;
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
static uint8_t start_fail(int rc, const char *verb, const char *prog, MsErr *err) {
  if (rc == UV_ENOENT || rc == UV_ENOTDIR) return ms_std_status(MS_STATUS_NOT_FOUND, err);
  if (rc == UV_EACCES || rc == UV_EPERM) return ms_std_status(MS_STATUS_PERMISSION_DENIED, err);
  *err = (MsErr){0};
  if (ms_std_cancelled()) return MS_STATUS_CANCELLED;
  MsStrBuild b = ms_strbuild_new();
  ms_strbuild_append_text(&b, verb);
  ms_strbuild_append_text(&b, prog);
  ms_strbuild_append_text(&b, ": ");
  ms_strbuild_append_text(&b, uv_strerror(rc));
  ms_err_set_span(err, ms_strbuild_span(&b));
  ms_strbuild_free(&b);
  return MS_STATUS_FAILED;
}
static void child_kill_group(MsChild *c) {
  if (c->group != NULL) ms_sys_group_kill(c->group);
}
static void child_sig(MsChild *c, bool force) {
  uv_mutex_lock(&c->lock);
  if (!c->exited && c->group != NULL) ms_sys_group_signal(c->group, force);
  uv_mutex_unlock(&c->lock);
}
static void child_wait_finished(MsChild *c) {
  if (!c->started) return;
  for (;;) {
    if (ms_sched_can_park()) {
      const uint64_t tok = ms_wake_slot_arm(&c->token);
      uv_mutex_lock(&c->lock);
      const bool fin = c->finished;
      uv_mutex_unlock(&c->lock);
      if (!fin) ms_token_park_shielded(tok);
      ms_wake_slot_disarm(&c->token, tok);
      if (fin) break;
    } else {
      uv_mutex_lock(&c->lock);
      while (!c->finished) uv_cond_wait(&c->done_cond, &c->lock);
      uv_mutex_unlock(&c->lock);
      break;
    }
  }
  c->started = false;
}
static void close_fd(int fd) {
  if (fd >= 0) (void)ms_file_close_fd(fd);
}
static void free_run(MsRun *r) {
  if (r != NULL) {
    byte_buf_free(&r->output[0]);
    byte_buf_free(&r->output[1]);
    ms_free(r->read_buf);
    ms_free(r);
  }
}
void ms_process_subprocess_free(void *obj) {
  if (obj == NULL) return;
  MsChild *c = (MsChild *)obj;
  child_kill_group(c);
  child_sig(c, true);
  child_wait_finished(c);
  for (int i = 0; i < 3; i++) close_fd(c->descriptors[i]);
  free_run(c->run);
  uv_cond_destroy(&c->done_cond);
  uv_mutex_destroy(&c->lock);
  if (c->group != NULL) ms_sys_group_free(c->group);
  ms_free(c);
}
static void on_child_handle_closed(uv_handle_t *h) {
  MsChild *c = h->data;
  if (--c->open_handles == 0) {
    uv_mutex_lock(&c->lock);
    c->finished = true;
    uv_cond_broadcast(&c->done_cond);
    uv_mutex_unlock(&c->lock);
    ms_wake_slot_wake(&c->token);
  }
}
static void close_once(uv_handle_t *h) {
  if (!uv_is_closing(h)) uv_close(h, on_child_handle_closed);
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
    close_once((uv_handle_t *)&c->sampler);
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
  (void)n;
  MsChild *c = h->data;
  MsRun *r = c->run;
  if (r->read_buf == NULL) r->read_buf = ms_alloc(CHUNK);
  *b = uv_buf_init((char *)r->read_buf, CHUNK);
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
  close_once((uv_handle_t *)p);
  child_progress(c);
}

typedef struct {
  MsServiceOp op;
  MsChild *c;
  const char *prog, *cwd;
  char **av, **ev;
  uv_stdio_container_t stdio[3];
  int parent[3];
  bool attach_run;
} ChildSpawnOp;

static void child_spawn_op(MsServiceOp *base) {
  ChildSpawnOp *o = (ChildSpawnOp *)base;
  MsChild *c = o->c;
  uv_loop_t *loop = (uv_loop_t *)ms_service_loop();
  c->process.data = c;
  const int rc = uv_spawn(loop, &c->process,
                          &(uv_process_options_t){.exit_cb = on_exit,
                                                  .file = o->prog,
                                                  .args = o->av,
                                                  .env = o->ev,
                                                  .cwd = o->cwd,
                                                  .flags = UV_PROCESS_DETACHED,
                                                  .stdio_count = 3,
                                                  .stdio = o->stdio});
  if (rc != 0) {
    c->open_handles = 1;
    c->started = true;
    uv_close((uv_handle_t *)&c->process, on_child_handle_closed);
    ms_service_op_done(base, rc);
    return;
  }
  c->open_handles = 1;
  c->pid = c->process.pid;
#ifdef _WIN32
  void *ph = c->process.process_handle;
#else
  void *ph = NULL;
#endif
  c->group = ms_sys_group_new(c->pid, ph);
  uv_timer_init(loop, &c->sampler);
  c->sampler.data = c;
  c->open_handles++;
  const int64_t pk = ms_sys_group_peak_resident(c->group, false);
  if (pk > c->max_resident) c->max_resident = pk;
  uv_timer_start(&c->sampler, sample_rss, SAMPLE_MS, SAMPLE_MS);
  if (o->attach_run) {
    MsRun *r = c->run;
    bool attached = true;
    for (int s = 0; s < 3 && attached; s++) {
      r->pipes[s].data = c;
      if (uv_pipe_init(loop, &r->pipes[s], 0) == 0) {
        c->open_handles++;
        r->open[s] = true;
        if (uv_pipe_open(&r->pipes[s], o->parent[s]) != 0) attached = false;
      } else {
        attached = false;
      }
    }
    uv_timer_init(loop, &r->deadline);
    uv_timer_init(loop, &r->delay);
    r->deadline.data = r->delay.data = r->write.data = c;
    c->open_handles += 2;
    if (!attached) {
      close_once((uv_handle_t *)&r->deadline);
      close_once((uv_handle_t *)&r->delay);
      for (int s = 0; s < 3; s++) close_pipe(r, s);
      c->started = true;
      ms_service_op_done(base, UV_EINVAL);
      return;
    }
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
  c->started = true;
  ms_service_op_done(base, 0);
}

static MsChild *spawn_child(const MsString *prog, const MsList *args, uint8_t has_cwd, const MsString *cwd,
                            uint8_t has_env, const MsList *env_pairs, const int64_t modes[3], int pipe_flags,
                            int parent[3], MsRun *run, uint8_t *status, MsErr *err) {
  MsChild *c = ms_alloc_zeroed(sizeof *c);
  c->run = run;
  for (int i = 0; i < 3; i++) {
    c->descriptors[i] = -1;
    parent[i] = -1;
  }
  if (uv_mutex_init(&c->lock) != 0 || uv_cond_init(&c->done_cond) != 0) {
    free_run(run);
    ms_free(c);
    *status = ms_std_text("cannot start the process", err);
    return NULL;
  }
  MsStackCStr p_buf, d_buf;
  const char *p = ms_stack_cstr_init(&p_buf, ms_string_span(prog));
  const char *d = has_cwd ? ms_stack_cstr_init(&d_buf, ms_string_span(cwd)) : NULL;
  char **av = cvec(args, prog), **ev = has_env ? cvec(env_pairs, NULL) : NULL;
  uv_stdio_container_t stdio[3];
  int theirs[3] = {-1, -1, -1};
  int rc = 0;
  for (int s = 0; s < 3 && rc == 0; s++) {
    stdio[s] =
        (uv_stdio_container_t){.flags = modes[s] == 1 ? UV_INHERIT_FD : UV_IGNORE, .data.fd = modes[s] == 1 ? s : 0};
    if (modes[s] == 0) {
      int ends[2];
      if (uv_pipe(ends, s == 0 ? 0 : pipe_flags, s == 0 ? pipe_flags : 0) != 0)
        rc = UV_EINVAL;
      else {
        parent[s] = ends[s == 0 ? 1 : 0];
        theirs[s] = ends[s == 0 ? 0 : 1];
        stdio[s] = (uv_stdio_container_t){.flags = UV_INHERIT_FD, .data.fd = theirs[s]};
      }
    }
  }
  if (rc != 0) {
    *status = ms_std_text("system call failed", err);
  } else {
    ChildSpawnOp *op = ms_service_op_new(sizeof *op, child_spawn_op);
    op->c = c;
    op->prog = p;
    op->cwd = d;
    op->av = av;
    op->ev = ev;
    __builtin_memcpy(op->stdio, stdio, sizeof stdio);
    __builtin_memcpy(op->parent, parent, sizeof op->parent);
    op->attach_run = run != NULL;
    rc = ms_service_run_sync(&op->op);
    if (rc != 0) *status = start_fail(rc, "fork/exec ", p, err);
  }
  for (int s = 0; s < 3; s++) {
    close_fd(theirs[s]);
    if (rc != 0 && (run == NULL || !run->open[s])) {
      close_fd(parent[s]);
      parent[s] = -1;
    }
  }
  ms_stack_cstr_free(&p_buf);
  if (has_cwd) ms_stack_cstr_free(&d_buf);
  free_cvec(av);
  free_cvec(ev);
  if (rc != 0) {
    ms_process_subprocess_free(c);
    return NULL;
  }
  return c;
}
uint8_t msstd_process_command_run_raw(const MsString *prog, const MsList *args, const MsList *input, int64_t limit,
                                      int64_t timeout_ns, uint8_t has_cwd, const MsString *cwd, uint8_t has_env,
                                      const MsList *env_pairs, MsCommandOut *out, MsErr *err) {
  MsRun *r = ms_alloc_zeroed(sizeof *r);
  r->remaining = limit;
  r->timeout_ns = timeout_ns;
  r->input_len = input->len;
  r->input = input->ptr;
  int parent[3];
  const int64_t modes[3] = {0, 0, 0};
  uint8_t status = MS_STATUS_OK;
  MsChild *c =
      spawn_child(prog, args, has_cwd, cwd, has_env, env_pairs, modes, UV_NONBLOCK_PIPE, parent, r, &status, err);
  if (c == NULL) return status;
  for (;;) {
    const uint64_t tok = ms_wake_slot_arm(&c->token);
    uv_mutex_lock(&c->lock);
    const bool fin = c->finished;
    uv_mutex_unlock(&c->lock);
    uint32_t res = 0;
    if (!fin) res = ms_token_park(tok, -1);
    ms_wake_slot_disarm(&c->token, tok);
    if (fin) {
      c->started = false;
      if (r->overflow)
        status = ms_std_status(MS_STATUS_OUTPUT_LIMIT, err);
      else if (r->timed_out)
        status = ms_std_status(MS_STATUS_TIMED_OUT, err);
      else if (r->kept_open && c->code == 0)
        status = ms_std_text(
            "the command finished but a background process kept its output open; close or redirect its "
            "output, or set a timeout",
            err);
      else {
        *out = (MsCommandOut){c->code,
                              {r->output[0].ptr, r->output[0].len, r->output[0].cap},
                              {r->output[1].ptr, r->output[1].len, r->output[1].cap},
                              c->max_resident};
        r->output[0] = r->output[1] = (ByteBuf){0};
        status = ms_std_status(MS_STATUS_OK, err);
      }
      break;
    }
    if ((res & MS_WAIT_CANCELLED) != 0) {
      child_kill_group(c);
      child_sig(c, true);
      child_wait_finished(c);
      status = ms_std_text("cancelled", err);
      break;
    }
  }
  ms_process_subprocess_free(c);
  return status;
}
uint8_t msstd_process_command_spawn_raw(const MsString *prog, const MsList *args, int64_t in_m, int64_t out_m,
                                        int64_t err_m, uint8_t has_cwd, const MsString *cwd, uint8_t has_env,
                                        const MsList *env_pairs, void **out, MsErr *err) {
  *out = NULL;
  int parent[3];
  const int64_t modes[3] = {in_m, out_m, err_m};
  uint8_t status = MS_STATUS_OK;
  MsChild *c =
      spawn_child(prog, args, has_cwd, cwd, has_env, env_pairs, modes, SPAWN_PIPE_FLAGS, parent, NULL, &status, err);
  if (c == NULL) return status;
  __builtin_memcpy(c->descriptors, parent, sizeof parent);
  *out = c;
  return ms_std_status(MS_STATUS_OK, err);
}
/* `which`: 0..2 stream id, 3 pid, 4 peak resident bytes. */
int64_t msstd_process_subprocess_get(void *h, int64_t which) {
  if (h == NULL) return which < 3 ? -1 : 0;
  MsChild *c = (MsChild *)h;
  if (which == 3) return c->pid;
  if (which == 4) {
    uv_mutex_lock(&c->lock);
    const int64_t pk = c->exited ? c->max_resident : 0;
    uv_mutex_unlock(&c->lock);
    return pk;
  }
  const int s = which < 0 ? 0 : (int)which;
  const int fd = c->descriptors[s];
  c->descriptors[s] = -1;
  return fd;
}
uint8_t msstd_process_subprocess_signal(void *h, int64_t sig, MsErr *err) {
  if (sig < 0 || sig >= MS_SYS_KILL_COUNT) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  if (h == NULL) return ms_std_status(MS_STATUS_OK, err);
  MsChild *c = (MsChild *)h;
  int rc = 0;
  uv_mutex_lock(&c->lock);
  if (!c->exited && c->started) rc = ms_sys_group_kill_send(c->group, (MsSysKill)sig);
  uv_mutex_unlock(&c->lock);
  return ms_std_kill(rc, err);
}
void msstd_process_subprocess_close(void *h) {
  if (h == NULL) return;
  MsChild *c = (MsChild *)h;
  if (c->stopped) return;
  c->stopped = true;
  child_sig(c, true);
  child_wait_finished(c);
  child_kill_group(c);
  for (int i = 0; i < 3; i++) {
    close_fd(c->descriptors[i]);
    c->descriptors[i] = -1;
  }
}
uint8_t msstd_process_subprocess_wait(void *h, uint8_t has_timeout, int64_t timeout_ns, int64_t *out, MsErr *err) {
  if (h == NULL) return ms_std_status(MS_STATUS_CLOSED, err);
  MsChild *c = (MsChild *)h;
  if (has_timeout != 0 && timeout_ns < 0) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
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
      return ms_std_status(MS_STATUS_OK, err);
    }
    if ((res & MS_WAIT_CANCELLED) != 0) return ms_std_text("cancelled", err);
    if (dl >= 0 && left <= 0) return ms_std_status(MS_STATUS_TIMED_OUT, err);
  }
}
uint8_t msstd_process_replace_raw(const MsString *prog, const MsList *args, const MsList *env_pairs, MsErr *err) {
  if (!ms_sys_process_can_exec()) return ms_std_status(MS_STATUS_UNSUPPORTED, err);
  if (args->len == 0) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  MsStackCStr p_buf;
  const char *p = ms_stack_cstr_init(&p_buf, ms_string_span(prog));
  char **av = cvec(args, NULL), **ev = cvec(env_pairs, NULL);
  const int rc = ms_sys_process_exec(p, av, ev);
  const uint8_t st = rc == UV_ENOTSUP ? ms_std_status(MS_STATUS_UNSUPPORTED, err) : start_fail(rc, "exec ", p, err);
  ms_stack_cstr_free(&p_buf);
  free_cvec(av);
  free_cvec(ev);
  return st;
}

/* ---- signal watchers (uv_signal_t on shared ms_service_loop) ---- */

static uv_once_t sig_reg_once = UV_ONCE_INIT;
static uv_mutex_t sig_reg_lock;
static MsSignalWatcher *sig_watchers;
static void sig_reg_init(void) { (void)uv_mutex_init(&sig_reg_lock); }

static void sig_push(MsSignalWatcher *w, int sig) {
  uv_mutex_lock(&w->lock);
  if (!w->closed && w->count < w->capacity) w->queue[(w->head + w->count++) % w->capacity] = (uint8_t)sig;
  uv_mutex_unlock(&w->lock);
  ms_wake_slot_wake(&w->parked);
}
static void on_sig_event(uv_signal_t *h, int sig) { sig_push((MsSignalWatcher *)h->data, sig); }
void ms_process_signal_deliver(int sig) {
  uv_once(&sig_reg_once, sig_reg_init);
  const uint64_t bit = sig >= 1 && sig <= MS_SYS_SIGNAL_MAX ? UINT64_C(1) << (sig - 1) : 0;
  uv_mutex_lock(&sig_reg_lock);
  for (MsSignalWatcher *w = sig_watchers; w != NULL; w = w->next)
    if ((w->mask & bit) != 0) sig_push(w, sig);
  uv_mutex_unlock(&sig_reg_lock);
}
static void on_sig_handle_closed(uv_handle_t *h) {
  MsSignalWatcher *w = (MsSignalWatcher *)h->data;
  if (--w->active_handles == 0 && w->stop_op != NULL) {
    MsServiceOp *op = w->stop_op;
    w->stop_op = NULL;
    ms_service_op_done(op, 0);
  }
}
typedef struct {
  MsServiceOp op;
  MsSignalWatcher *w;
} SigOp;
static void sig_start_op(MsServiceOp *base) {
  MsSignalWatcher *w = ((SigOp *)base)->w;
  uv_loop_t *loop = (uv_loop_t *)ms_service_loop();
  size_t k = 0;
  int rc = 0;
  for (int s = 1; s <= MS_SYS_SIGNAL_MAX && rc == 0; s++) {
    if ((w->mask & (UINT64_C(1) << (s - 1))) == 0) continue;
    uv_signal_t *h = &w->handles[k];
    h->data = w;
    rc = uv_signal_init(loop, h);
    if (rc != 0) break;
    w->active_handles++;
    rc = uv_signal_start(h, on_sig_event, s);
    if (rc != 0) {
      uv_close((uv_handle_t *)h, on_sig_handle_closed);
#ifdef _WIN32
      if (rc == UV_EINVAL) {
        rc = 0;
        k++;
        continue;
      }
#endif
      break;
    }
    k++;
  }
  w->nhandles = k;
  ms_service_op_done(base, rc);
}
static void sig_stop_op(MsServiceOp *base) {
  MsSignalWatcher *w = ((SigOp *)base)->w;
  for (size_t i = 0; i < w->nhandles; i++) {
    uv_signal_stop(&w->handles[i]);
    if (!uv_is_closing((uv_handle_t *)&w->handles[i])) uv_close((uv_handle_t *)&w->handles[i], on_sig_handle_closed);
  }
  w->nhandles = 0;
  if (w->active_handles == 0)
    ms_service_op_done(base, 0);
  else
    w->stop_op = base;
}
static void sig_stop_watcher(MsSignalWatcher *w) {
  if (!w->started) return;
  w->started = false;
  uv_mutex_lock(&sig_reg_lock);
  for (MsSignalWatcher **link = &sig_watchers; *link != NULL; link = &(*link)->next) {
    if (*link == w) {
      *link = w->next;
      break;
    }
  }
  uv_mutex_unlock(&sig_reg_lock);
  SigOp *op = ms_service_op_new(sizeof *op, sig_stop_op);
  op->w = w;
  (void)ms_service_run_sync(&op->op);
}
void ms_process_signal_free(void *o) {
  if (o == NULL) return;
  MsSignalWatcher *w = (MsSignalWatcher *)o;
  sig_stop_watcher(w);
  uv_mutex_destroy(&w->lock);
  ms_free(w->handles);
  ms_free(w->queue);
  ms_free(w);
}
uint8_t msstd_process_watch_signals(const MsList *signals, uint8_t has_cap, int64_t cap, void **out, MsErr *err) {
  *out = NULL;
  const int64_t sz = has_cap != 0 ? cap : DEF_CAP;
  if (signals->len == 0 || sz < 1 || sz > MAX_CAP) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
  uint64_t mask = 0;
  size_t count = 0;
  const int64_t *p = (const int64_t *)(const void *)signals->ptr;
  for (size_t i = 0; i < signals->len; i++) {
    if (!ms_sys_signal_valid(p[i])) return ms_std_status(MS_STATUS_INVALID_INPUT, err);
    const uint64_t bit = UINT64_C(1) << (p[i] - 1);
    if ((mask & bit) == 0) {
      mask |= bit;
      count++;
    }
  }
  uv_once(&sig_reg_once, sig_reg_init);
  MsSignalWatcher *w = ms_alloc_zeroed(sizeof *w);
  (void)uv_mutex_init(&w->lock);
  w->mask = mask;
  w->capacity = (size_t)sz;
  w->queue = ms_alloc(w->capacity);
  w->handles = ms_alloc_zeroed(count * sizeof *w->handles);
  w->started = true;
  uv_mutex_lock(&sig_reg_lock);
  w->next = sig_watchers;
  sig_watchers = w;
  uv_mutex_unlock(&sig_reg_lock);
  SigOp *op = ms_service_op_new(sizeof *op, sig_start_op);
  op->w = w;
  const int rc = ms_service_run_sync(&op->op);
  if (rc != 0) {
    ms_process_signal_free(w);
    return ms_std_uv(rc, "signal", ms_span_of(NULL, 0), err);
  }
  *out = w;
  return ms_std_status(MS_STATUS_OK, err);
}
uint8_t msstd_process_signal_next(void *o, int64_t *out, MsErr *err) {
  if (o == NULL) return ms_std_status(MS_STATUS_CLOSED, err);
  MsSignalWatcher *w = (MsSignalWatcher *)o;
  for (;;) {
    uv_mutex_lock(&w->lock);
    if (w->closed) {
      uv_mutex_unlock(&w->lock);
      return ms_std_status(MS_STATUS_CLOSED, err);
    }
    if (w->count > 0) {
      *out = w->queue[w->head];
      w->head = (w->head + 1) % w->capacity;
      w->count--;
      uv_mutex_unlock(&w->lock);
      return ms_std_status(MS_STATUS_OK, err);
    }
    const uint64_t tok = ms_wake_slot_arm(&w->parked);
    uv_mutex_unlock(&w->lock);
    if (ms_std_cancelled() || ms_task_read_limit_passed()) {
      const bool canc = ms_std_cancelled();
      ms_wake_slot_disarm(&w->parked, tok);
      return canc ? ms_std_text("cancelled", err) : ms_std_status(MS_STATUS_TIMED_OUT, err);
    }
    const uint32_t res = ms_token_park(tok, -1);
    ms_wake_slot_disarm(&w->parked, tok);
    if ((res & MS_WAIT_CANCELLED) != 0) return ms_std_text("cancelled", err);
  }
}
void msstd_process_signal_close(void *o) {
  if (o == NULL) return;
  MsSignalWatcher *w = (MsSignalWatcher *)o;
  uv_mutex_lock(&w->lock);
  const bool was_closed = w->closed;
  w->closed = true;
  uv_mutex_unlock(&w->lock);
  if (!was_closed) {
    ms_wake_slot_wake(&w->parked);
    sig_stop_watcher(w);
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
/* Descriptor steps: a read answers OK with bytes, OK with empty bytes when not ready, NONE at EOF, or FAILED. */
uint8_t ms_fd_read(int64_t fd, uint8_t check_ready, uint64_t cap, MsBytes *out, MsErr *err) {
  *out = (MsBytes){0};
  ms_err_set(err, ms_string_empty());
  if (fd < 0) return MS_STATUS_NONE;
  if (check_ready != 0 && !ms_sys_fd_readable_now((int)fd)) return MS_STATUS_OK;
  if (cap == 0) return MS_STATUS_OK;
  uint8_t *buf = ms_alloc((size_t)cap);
  const int64_t r = xfer_sync((uv_file)fd, buf, (size_t)cap, false, -1);
  if (r > 0) {
    const size_t n = (size_t)r;
    if (n < (size_t)cap / 2) {
      *out = ms_bytes_from_span(ms_span_of(buf, n));
      ms_free(buf);
    } else
      *out = (MsBytes){.ptr = buf, .len = n, .cap = (size_t)cap};
    return MS_STATUS_OK;
  }
  ms_free(buf);
  if (r == 0) return MS_STATUS_NONE;
  if (r == UV_EAGAIN) return MS_STATUS_OK;
  ms_err_set(err, fd_err_text("read", (int)r));
  return MS_STATUS_FAILED;
}
/* Writes `data[start..]`: OK with `*wrote` bytes, OK with 0 when full, or FAILED with text. */
uint8_t ms_fd_write(int64_t fd, const MsBytes *data, uint64_t start, uint64_t *wrote, MsErr *err) {
  *wrote = 0;
  ms_err_set(err, ms_string_empty());
  if (fd < 0 || start >= data->len) return MS_STATUS_OK;
  const int64_t r =
      xfer_sync((uv_file)fd, (uint8_t *)(uintptr_t)data->ptr + start, (size_t)(data->len - start), true, -1);
  if (r > 0) {
    *wrote = (uint64_t)r;
    return MS_STATUS_OK;
  }
  if (r == UV_EAGAIN) return MS_STATUS_OK;
  ms_err_set(err, fd_err_text("write", r < 0 ? (int)r : 0));
  return MS_STATUS_FAILED;
}
void msrt_fd_close(int64_t fd) { close_fd((int)fd); }
