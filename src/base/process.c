/* Running a child program (see process.h), on libuv's process and file calls so every host takes the same code. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */

#include "base/process.h"
#include "base/duration.h"
#include <stdio.h>
#include <stdlib.h>
#include "base/parallel.h"
#include <stdatomic.h>
#include "base/clock.h"

#include <uv.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "base/alloc.h"
#include "base/env.h"
#include "base/fatal.h"
#include "base/file.h"
#include "base/ostext.h"
#include "base/path.h"

enum { LOG_MODE = 0600 };

enum { SUPERVISE_MS = 10, KILL_SIGNAL = 9 };

typedef struct Exit {
  int64_t status;
  int signal;
  uv_timer_t timer;
  const MsProcessSpec *spec;
  uv_process_t *process;
  bool supervised;
} Exit;

static void stop_timer(Exit *done) {
  if (done->supervised) {
    done->supervised = false;
    uv_timer_stop(&done->timer);
    uv_close((uv_handle_t *)&done->timer, NULL);
  }
}

static void on_exit(uv_process_t *process, int64_t status, int signal) {
  Exit *done = process->data;
  done->status = status;
  done->signal = signal;
  stop_timer(done);
  uv_close((uv_handle_t *)process, NULL);
}

static void on_tick(uv_timer_t *timer) {
  Exit *done = timer->data;
  if (done->spec->supervise(done->spec->supervise_context)) {
    stop_timer(done);
    (void)uv_process_kill(done->process, KILL_SIGNAL);
  }
}

/* The argument vector libuv takes: NUL-terminated copies and a NULL-ended pointer array. */
typedef struct Arguments {
  MsOsText *texts; /* owned */
  char **pointers; /* owned: NULL-terminated, into `texts` */
  size_t count;
} Arguments;

static Arguments arguments_new(const MsProcessSpec *spec) {
  size_t slots = 0;
  size_t text_bytes = 0;
  if (!ms_size_add(spec->argc, 1, &slots) || !ms_size_mul(spec->argc, sizeof(MsOsText), &text_bytes) ||
      !ms_size_mul(slots, sizeof(char *), &slots)) {
    ms_fatal(MS_FATAL_OVERFLOW, "argument count");
  }
  Arguments arguments = {.texts = ms_alloc(text_bytes), .pointers = ms_alloc(slots), .count = spec->argc};
  for (size_t index = 0; index < spec->argc; index++) {
    arguments.texts[index] = ms_os_text_new(spec->argv[index]);
    arguments.pointers[index] = arguments.texts[index].ptr;
  }
  arguments.pointers[spec->argc] = NULL;
  return arguments;
}

static void arguments_free(Arguments *arguments) {
  for (size_t index = 0; index < arguments->count; index++) ms_os_text_free(&arguments->texts[index]);
  ms_free(arguments->texts);
  ms_free(arguments->pointers);
}

/* The child's environment: the inherited one with the spec's NAME=VALUE texts set. NULL (inherit) when there are none. */
typedef struct Environment {
  uv_env_item_t *items; /* the inherited variables, from libuv */
  int count;
  MsOsText *texts; /* owned: the spec's own variables */
  char **pointers; /* owned: NULL-terminated */
  char **joined; /* owned strings for the inherited variables */
  size_t joined_count;
} Environment;

static bool overridden(const MsProcessSpec *spec, const char *name) {
  for (size_t i = 0; i < spec->envc; i++) {
    size_t length = 0;
    while (name[length] != 0 && name[length] != '=') length++;
    if (spec->env[i].len > length && spec->env[i].ptr[length] == '=' &&
        __builtin_strncmp((const char *)spec->env[i].ptr, name, length) == 0) {
      return true;
    }
  }
  return false;
}

static bool environment_new(const MsProcessSpec *spec, Environment *environment) {
  *environment = (Environment){0};
  if (spec->envc == 0) return true;
  if (uv_os_environ(&environment->items, &environment->count) < 0) return false;
  const size_t slots = (size_t)environment->count + spec->envc + 1;
  environment->pointers = ms_alloc(slots * sizeof(char *));
  environment->joined = ms_alloc(((size_t)environment->count + 1) * sizeof(char *));
  size_t used = 0;
  for (int i = 0; i < environment->count; i++) {
    const size_t name = __builtin_strlen(environment->items[i].name);
    const size_t value = __builtin_strlen(environment->items[i].value);
    char *entry = ms_alloc(name + value + 2);
    __builtin_memcpy(entry, environment->items[i].name, name);
    entry[name] = '=';
    __builtin_memcpy(entry + name + 1, environment->items[i].value, value + 1);
    environment->joined[environment->joined_count++] = entry;
    if (!overridden(spec, entry)) environment->pointers[used++] = entry;
  }
  environment->texts = ms_alloc(spec->envc * sizeof(MsOsText));
  for (size_t i = 0; i < spec->envc; i++) {
    environment->texts[i] = ms_os_text_new(spec->env[i]);
    environment->pointers[used++] = environment->texts[i].ptr;
  }
  environment->pointers[used] = NULL;
  return true;
}

static void environment_free(Environment *environment, size_t envc) {
  for (size_t i = 0; i < envc && environment->texts != NULL; i++) ms_os_text_free(&environment->texts[i]);
  for (size_t i = 0; i < environment->joined_count; i++) ms_free(environment->joined[i]);
  ms_free(environment->texts);
  ms_free(environment->pointers);
  ms_free(environment->joined);
  if (environment->items != NULL) uv_os_free_environ(environment->items, environment->count);
}

static void fail_with(int code, MsStrBuild *error) { ms_strbuild_append_text(error, uv_strerror(code)); }

/* `what path: reason`, so a missing tool or file names itself. */
static void fail_at(const char *what, MsSpan path, int code, MsStrBuild *error) {
  ms_strbuild_append_text(error, what);
  ms_strbuild_append_byte(error, ' ');
  ms_strbuild_append(error, path);
  ms_strbuild_append_text(error, ": ");
  fail_with(code, error);
}

/* Whether `directory`/`name` is an executable file, with its path in `*path` when it is; libuv has no PATH lookup that
 * stays in one process (it forks once per directory), so the caller walks the directories. */
static bool executable_in(MsSpan directory, MsSpan name, MsStrBuild *path) {
  MsStrBuild candidate = ms_strbuild_new();
  ms_strbuild_append(&candidate, directory.len == 0 ? ms_span_of_text(".") : directory);
  ms_strbuild_append_byte(&candidate, '/');
  ms_strbuild_append(&candidate, name);
#ifdef _WIN32
  const bool has_exe = name.len >= 4 && name.ptr[name.len - 4] == '.' &&
                       (name.ptr[name.len - 3] == 'e' || name.ptr[name.len - 3] == 'E') &&
                       (name.ptr[name.len - 2] == 'x' || name.ptr[name.len - 2] == 'X') &&
                       (name.ptr[name.len - 1] == 'e' || name.ptr[name.len - 1] == 'E');
  if (!has_exe) ms_strbuild_append_text(&candidate, ".exe");
#endif
  const MsSpan cand = ms_strbuild_span(&candidate);
  MsOsText text = ms_os_text_new(cand);
  uv_fs_t request;
  const bool found = uv_fs_access(NULL, &request, text.ptr, X_OK, NULL) == 0 && ms_file_is_regular(cand);
  uv_fs_req_cleanup(&request);
  ms_os_text_free(&text);
  if (found && path != NULL) ms_strbuild_append(path, cand);
  ms_strbuild_free(&candidate);
  return found;
}

/* Finds `name` in PATH, writing its path to `*path` when `path` is not NULL. */
static bool find_in_path(MsSpan name, MsStrBuild *path) {
#ifdef _WIN32
  const uint8_t separator = ';';
#else
  const uint8_t separator = ':';
#endif
  MsString search = ms_string_empty();
  bool found = false;
  if (name.len != 0 && ms_env_get("PATH", &search)) {
    MsSpan rest = ms_string_span(&search);
    while (!found) {
      size_t end = 0;
      while (end < rest.len && rest.ptr[end] != separator) end++;
      found = executable_in(ms_span_of(rest.ptr, end), name, path);
      if (end >= rest.len) break;
      rest = ms_span_of(rest.ptr + end + 1, rest.len - end - 1);
    }
  }
  ms_string_release(&search);
  return found;
}

bool ms_process_find(MsSpan name) { return find_in_path(name, NULL); }

/* Whether `name` is a bare program name (no directory part), which the spawn would otherwise look up in PATH itself. */
static bool is_bare(const char *name) {
  for (const char *at = name; *at != 0; at++)
    if (*at == '/' || *at == '\\') return false;
  return true;
}

/* Starts the program with the log as its output and waits for it; false with `error` set when it cannot run. */
static bool spawn_and_wait(const MsProcessSpec *spec, const int fds[2], int *exit_status, MsStrBuild *error) {
  uv_loop_t loop;
  int code = uv_loop_init(&loop);
  if (code < 0) {
    fail_with(code, error);
    return false;
  }
  Arguments arguments = arguments_new(spec);
  MsOsText directory = ms_os_text_new(spec->directory);
  uv_stdio_container_t stdio[3] = {
      {.flags = spec->inherit ? UV_INHERIT_FD : UV_IGNORE, .data.fd = 0},
      {.flags = UV_INHERIT_FD, .data.fd = spec->inherit ? 1 : fds[0]},
      {.flags = UV_INHERIT_FD, .data.fd = spec->inherit || spec->inherit_error ? 2 : fds[1]}};
  Exit done = {.status = -1, .signal = 0, .spec = spec};
  uv_process_t process = {.data = &done};
  done.process = &process;
  Environment environment;
  if (!environment_new(spec, &environment)) {
    fail_with(UV_ENOMEM, error);
    arguments_free(&arguments);
    ms_os_text_free(&directory);
    (void)uv_loop_close(&loop);
    return false;
  }
  /* A bare name is looked up once here: libuv would fork a child for every PATH directory it tries. */
  MsStrBuild resolved = ms_strbuild_new();
  const char *file = arguments.pointers[0];
  if (is_bare(file) && find_in_path(ms_span_of_text(file), &resolved)) {
    ms_strbuild_append_byte(&resolved, 0);
    file = (const char *)ms_strbuild_span(&resolved).ptr;
  }
  const uv_process_options_t options = {.exit_cb = on_exit,
                                        .file = file,
                                        .args = arguments.pointers,
                                        .env = environment.pointers,
                                        .cwd = spec->directory.len == 0 ? NULL : directory.ptr,
                                        .flags = UV_PROCESS_WINDOWS_HIDE,
                                        .stdio_count = 3,
                                        .stdio = stdio};
  code = uv_spawn(&loop, &process, &options);
  if (code < 0) {
    fail_at("start", ms_span_of_text(options.file), code, error);
    /* A failed spawn leaves the process handle on the loop, and with it the SIGCHLD watcher in libuv's process-wide
     * signal tree. Closing the handle lets the loop close; a loop left open keeps a watcher whose memory is this frame,
     * and the next signal handled or registered by any thread walks freed stack. */
    uv_close((uv_handle_t *)&process, NULL);
    (void)uv_run(&loop, UV_RUN_DEFAULT);
  } else {
    if (spec->supervise != NULL && uv_timer_init(&loop, &done.timer) == 0) {
      done.supervised = true;
      done.timer.data = &done;
      (void)uv_timer_start(&done.timer, on_tick, SUPERVISE_MS, SUPERVISE_MS);
    }
    (void)uv_run(&loop, UV_RUN_DEFAULT);
    *exit_status = done.signal != 0 ? (spec->inherit ? 128 + done.signal : -1) : (int)done.status;
  }
  ms_strbuild_free(&resolved);
  ms_os_text_free(&directory);
  arguments_free(&arguments);
  environment_free(&environment, spec->envc);
  (void)uv_loop_close(&loop);
  return code >= 0;
}

static int open_log(MsSpan path) {
  MsOsText log = ms_os_text_new(path);
  uv_fs_t request;
  const int fd = uv_fs_open(NULL, &request, log.ptr, UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_TRUNC, LOG_MODE, NULL);
  uv_fs_req_cleanup(&request);
  ms_os_text_free(&log);
  return fd;
}

bool ms_process_run(const MsProcessSpec *spec, int *exit_status, MsStrBuild *error) {
  int fds[2] = {-1, -1};
  if (!spec->inherit) {
    fds[0] = open_log(spec->log_path);
    fds[1] = spec->inherit_error ? -1 : (spec->error_path.len > 0 && fds[0] >= 0 ? open_log(spec->error_path) : fds[0]);
    if (fds[0] < 0 || (fds[1] < 0 && !spec->inherit_error)) {
      fail_at("open", fds[0] < 0 ? spec->log_path : spec->error_path, fds[0] < 0 ? fds[0] : fds[1], error);
      if (fds[0] >= 0) (void)ms_file_close_fd(fds[0]);
      return false;
    }
  }
  const bool ok = spawn_and_wait(spec, fds, exit_status, error);
  if (!spec->inherit) {
    (void)ms_file_close_fd(fds[0]);
    if (fds[1] >= 0 && fds[1] != fds[0]) (void)ms_file_close_fd(fds[1]);
  }
  return ok;
}

static void append_trimmed_log(MsSpan log_path, MsStrBuild *out) {
  MsBytes text = {0};
  if (!ms_file_read(log_path, &text)) return;
  size_t end = text.len;
  while (end > 0 && (text.ptr[end - 1] == '\n' || text.ptr[end - 1] == '\r' || text.ptr[end - 1] == ' ')) end--;
  ms_strbuild_append(out, ms_span_of(text.ptr, end));
  ms_bytes_free(&text);
}

bool ms_process_run_logged(MsSpan what, const MsProcessSpec *spec, MsStrBuild *why) {
  int status = 0;
  MsStrBuild reason = ms_strbuild_new();
  if (!ms_process_run(spec, &status, &reason)) {
    ms_strbuild_append_text(why, "cannot run ");
    ms_strbuild_append(why, what);
    ms_strbuild_append_text(why, ": ");
    ms_strbuild_append(why, ms_strbuild_span(&reason));
    ms_strbuild_free(&reason);
    return false;
  }
  ms_strbuild_free(&reason);
  if (status == 0) return true;
  ms_strbuild_append(why, what);
  ms_strbuild_append_text(why, " failed: ");
  append_trimmed_log(spec->log_path, why);
  return false;
}

bool ms_process_executable(MsString *out) {
  char buffer[4096];
  size_t size = sizeof buffer;
  if (uv_exepath(buffer, &size) != 0) return false;
  ms_path_from_os(buffer, size);
  ms_string_release(out);
  *out = ms_string_from_span(ms_span_of((const uint8_t *)buffer, size));
  return true;
}

/* ---- Merged from src/base/duration.c ---- */
/* Owns duration.h. */

typedef struct Unit {
  const char *name;
  int64_t nanoseconds;
} Unit;

static const Unit UNITS[] = {{"ns", 1},       {"us", 1000},      {"\xc2\xb5s", 1000}, {"\xce\xbcs", 1000},
                             {"ms", 1000000}, {"s", 1000000000}, {"m", 60000000000},  {"h", 3600000000000}};

static bool is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

static size_t digits(MsSpan text, size_t at) {
  size_t end = at;
  while (end < text.len && is_digit(text.ptr[end])) end++;
  return end;
}

static bool unit_scale(MsSpan unit, int64_t *scale) {
  for (size_t i = 0; i < sizeof UNITS / sizeof UNITS[0]; i++) {
    if (ms_span_is_text(unit, UNITS[i].name)) {
      *scale = UNITS[i].nanoseconds;
      return true;
    }
  }
  return false;
}

static bool whole_value(MsSpan text, int64_t scale, int64_t *total) {
  int64_t value = 0;
  for (size_t i = 0; i < text.len; i++)
    if (__builtin_mul_overflow(value, 10, &value) || __builtin_add_overflow(value, text.ptr[i] - '0', &value))
      return false;
  int64_t scaled = 0;
  return !__builtin_mul_overflow(value, scale, &scaled) && !__builtin_add_overflow(*total, scaled, total);
}

/* floor(fraction * scale), by evaluating the decimal digits from the last. */
static int64_t fraction_value(MsSpan fraction, int64_t scale) {
  long double nanos = 0;
  for (size_t i = fraction.len; i > 0; i--)
    nanos = ((long double)(fraction.ptr[i - 1] - '0') * (long double)scale + nanos) / 10;
  return (int64_t)nanos;
}

/* One `<number><unit>` component at `*at`, added to `total`. */
static bool component(MsSpan text, size_t *at, int64_t *total) {
  const size_t whole_end = digits(text, *at);
  const MsSpan whole = ms_span_of(text.ptr + *at, whole_end - *at);
  MsSpan fraction = {0};
  size_t next = whole_end;
  if (next < text.len && text.ptr[next] == '.') {
    const size_t end = digits(text, next + 1);
    fraction = ms_span_of(text.ptr + next + 1, end - next - 1);
    next = end;
  }
  if (whole.len == 0 && fraction.len == 0) return false;
  size_t unit_end = next;
  while (unit_end < text.len && text.ptr[unit_end] != '.' && !is_digit(text.ptr[unit_end])) unit_end++;
  int64_t scale = 0;
  if (!unit_scale(ms_span_of(text.ptr + next, unit_end - next), &scale) || !whole_value(whole, scale, total) ||
      __builtin_add_overflow(*total, fraction_value(fraction, scale), total)) {
    return false;
  }
  *at = unit_end;
  return true;
}

bool ms_duration_parse(MsSpan text, int64_t *nanoseconds) {
  size_t at = 0;
  const bool negative = text.len > 0 && text.ptr[0] == '-';
  at = text.len > 0 && (text.ptr[0] == '-' || text.ptr[0] == '+') ? 1 : 0;
  if (ms_span_equal(ms_span_of(text.ptr + at, text.len - at), ms_span_of_text("0"))) {
    *nanoseconds = 0;
    return true;
  }
  if (at >= text.len) return false;
  int64_t total = 0;
  while (at < text.len)
    if (!component(text, &at, &total)) return false;
  *nanoseconds = negative ? -total : total;
  return true;
}

/* ---- Merged from src/base/env.c ---- */
/* Owns reading the process environment (see env.h). */

/* Reads through libuv, as the runtime's `env` module sets and reads: on Windows `getenv` answers from the C library's
 * copy of the environment taken at start, which a later `SetEnvironmentVariable` (what `uv_os_setenv` calls) never
 * reaches, so the compiler and the program it runs would disagree about a variable set in the process. */
bool ms_env_get(const char *name, MsString *out) {
  char stack[512];
  size_t size = sizeof stack;
  int code = uv_os_getenv(name, stack, &size);
  if (code == 0) {
    *out = ms_string_from_span(ms_span_of((const uint8_t *)stack, size));
    return true;
  }
  if (code != UV_ENOBUFS) return false;
  char *heap = ms_alloc(size);
  code = uv_os_getenv(name, heap, &size);
  const bool found = code == 0;
  if (found) *out = ms_string_from_span(ms_span_of((const uint8_t *)heap, size));
  ms_free(heap);
  return found;
}

/* ---- Merged from src/base/fatal.c ---- */
/* Owns the fatal handler hook and the default handler (see fatal.h). */

/* The one mutable global of base: set once at start-up, before threads. */
static MsFatalHandler installed_handler = NULL;

static MS_NORETURN void default_handler(MsFatalKind kind, MsSpan message) {
  (void)fwrite("fatal: ", 1, 7, stderr);
  if (message.len != 0) (void)fwrite(message.ptr, 1, message.len, stderr);
  (void)fwrite("\n", 1, 1, stderr);
  exit(kind == MS_FATAL_OUT_OF_MEMORY ? MS_EXIT_RESOURCE : MS_EXIT_FAULT);
}

void ms_fatal_install(MsFatalHandler handler) { installed_handler = handler; }

void ms_fatal(MsFatalKind kind, const char *message) {
  const MsFatalHandler handler = installed_handler != NULL ? installed_handler : default_handler;
  handler(kind, ms_span_of_text(message));
  abort(); /* a handler that returns breaks its contract */
}

/* ---- Merged from src/base/parallel.c ---- */
/* Runs the steps of a loop on every core (see parallel.h). */

typedef struct Loop {
  void (*step)(void *context, size_t worker, size_t index);
  void *context;
  size_t count;
  size_t batch;
  atomic_size_t next;
} Loop;

static void work(Loop *loop, size_t worker) {
  for (;;) {
    const size_t first = atomic_fetch_add(&loop->next, loop->batch);
    if (first >= loop->count) return;
    const size_t end = first + loop->batch < loop->count ? first + loop->batch : loop->count;
    for (size_t index = first; index < end; index++) loop->step(loop->context, worker, index);
  }
}

typedef struct Start {
  Loop *loop;
  size_t worker;
} Start;

static void thread_main(void *argument) {
  const Start *start = argument;
  work(start->loop, start->worker);
}

size_t ms_parallel_for(size_t count, size_t grain, void (*step)(void *context, size_t worker, size_t index),
                       void *context) {
  size_t workers = uv_available_parallelism();
  workers = workers > MS_PARALLEL_MAX_WORKERS ? MS_PARALLEL_MAX_WORKERS : workers;
  grain = grain == 0 ? 1 : grain;
  const size_t useful = (count + grain - 1) / grain;
  workers = workers > useful ? useful : workers;
  Loop loop = {.step = step, .context = context, .count = count, .batch = grain};
  atomic_init(&loop.next, 0);
  if (workers <= 1) {
    work(&loop, 0);
    return 1;
  }
  uv_thread_t threads[MS_PARALLEL_MAX_WORKERS];
  Start starts[MS_PARALLEL_MAX_WORKERS];
  size_t started = 0;
  /* The caller is worker 0; a thread that cannot start only leaves its share to the others. */
  for (; started + 1 < workers; started++) {
    starts[started] = (Start){&loop, started + 1};
    if (uv_thread_create(&threads[started], thread_main, &starts[started]) != 0) break;
  }
  work(&loop, 0);
  for (size_t index = 0; index < started; index++) (void)uv_thread_join(&threads[index]);
  return started + 1;
}

/* ---- Monotonic clock and build timing (merged from clock.c) ---- */

int64_t ms_clock_ns(void) { return (int64_t)uv_hrtime(); }

bool ms_build_times_enabled(void) {
  MsString value = ms_string_empty();
  const bool set = ms_env_get("MS_BUILD_TIMES", &value) && !ms_span_is_text(ms_string_span(&value), "0");
  ms_string_release(&value);
  return set;
}

void ms_build_time_step(bool report, const char *step, int64_t *mark) {
  const int64_t now = ms_clock_ns();
  if (report) (void)fprintf(stderr, "ms build: %-8s %7.1f ms\n", step, (double)(now - *mark) / 1e6);
  *mark = now;
}
