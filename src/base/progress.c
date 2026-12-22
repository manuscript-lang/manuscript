/* Owns base/progress.h: thread-safe transient build progress on stderr. */
#define _POSIX_C_SOURCE 200809L

#include "base/progress.h"

#include <stdio.h>
#include <uv.h>

#ifdef _WIN32
#include <io.h>
static bool stderr_is_tty(void) { return _isatty(_fileno(stderr)) != 0; }
#else
#include <unistd.h>
static bool stderr_is_tty(void) { return isatty(STDERR_FILENO) != 0; }
#endif

#include "base/clock.h"
#include "base/cstr.h"
#include "base/env.h"
#include "base/string.h"

enum {
  SHOW_DELAY_NS = 50000000, /* 50 ms: skip fast cache hits without leaving a blank screen on real compiles */
  REDRAW_INTERVAL_NS = 50000000 /* 50 ms: cap unit counter redraw rate */
};

typedef struct ProgressState {
  bool active;
  bool is_tty;
  bool forced;
  bool drawn;
  int64_t start_ns;
  int64_t last_draw_ns;
  char last_line[128];
} ProgressState;

static uv_once_t progress_once = UV_ONCE_INIT;
static uv_mutex_t progress_lock;
static ProgressState progress_state;

static void init_progress_lock(void) { (void)uv_mutex_init(&progress_lock); }

static bool term_is_dumb(void) {
  MsString value = ms_string_empty();
  const bool dumb = ms_env_get("TERM", &value) && ms_span_is_text(ms_string_span(&value), "dumb");
  ms_string_release(&value);
  return dumb;
}

size_t ms_progress_format_items(char *buf, size_t cap, const char *label, const char *noun, uint32_t done,
                                uint32_t total, uint32_t cached) {
  if (buf == NULL || cap == 0 || label == NULL) return 0;
  const char *unit = noun != NULL ? noun : "units";
  int n = 0;
  if (total > 1 && cached > 0)
    n = snprintf(buf, cap, "%s %u/%u %s (%u cached)...", label, done, total, unit, cached);
  else if (total > 1)
    n = snprintf(buf, cap, "%s %u/%u %s...", label, done, total, unit);
  else if (cached > 0)
    n = snprintf(buf, cap, "%s (%u cached)...", label, cached);
  else
    n = snprintf(buf, cap, "%s...", label);
  if (n < 0) {
    buf[0] = '\0';
    return 0;
  }
  return (size_t)n < cap ? (size_t)n : cap - 1;
}

size_t ms_progress_format(char *buf, size_t cap, const char *label, uint32_t done, uint32_t total, uint32_t cached) {
  return ms_progress_format_items(buf, cap, label, "units", done, total, cached);
}

void ms_progress_begin(bool json) {
  uv_once(&progress_once, init_progress_lock);
  MsString env = ms_string_empty();
  const bool has_env = ms_env_get("MS_PROGRESS", &env) && ms_string_span(&env).len > 0;
  const bool force_off = has_env && ms_span_is_text(ms_string_span(&env), "0");
  const bool force_on = has_env && !force_off;
  ms_string_release(&env);

  const bool tty = stderr_is_tty();
  const bool enabled = !force_off && !json && (force_on || (tty && !ms_build_times_enabled() && !term_is_dumb()));

  uv_mutex_lock(&progress_lock);
  progress_state = (ProgressState){
      .active = enabled,
      .is_tty = tty,
      .forced = force_on,
      .drawn = false,
      .start_ns = ms_clock_ns(),
      .last_draw_ns = 0,
  };
  uv_mutex_unlock(&progress_lock);
}

static void progress_emit(const char *line, bool important) {
  uv_once(&progress_once, init_progress_lock);
  uv_mutex_lock(&progress_lock);
  if (!progress_state.active) {
    uv_mutex_unlock(&progress_lock);
    return;
  }
  const int64_t now = ms_clock_ns();
  if (!progress_state.forced && !progress_state.drawn && now - progress_state.start_ns < SHOW_DELAY_NS) {
    uv_mutex_unlock(&progress_lock);
    return;
  }
  const int64_t interval = progress_state.is_tty ? REDRAW_INTERVAL_NS : REDRAW_INTERVAL_NS * 10;
  if (!important && progress_state.drawn && now - progress_state.last_draw_ns < interval) {
    uv_mutex_unlock(&progress_lock);
    return;
  }
  if (ms_cstr_equal(progress_state.last_line, line)) {
    uv_mutex_unlock(&progress_lock);
    return;
  }
  (void)snprintf(progress_state.last_line, sizeof progress_state.last_line, "%s", line);
  progress_state.last_draw_ns = now;
  progress_state.drawn = true;
  if (progress_state.is_tty)
    (void)fprintf(stderr, "\r\x1b[2K  %s", line);
  else
    (void)fprintf(stderr, "  %s\n", line);
  (void)fflush(stderr);
  uv_mutex_unlock(&progress_lock);
}

void ms_progress_phase(const char *label) {
  char line[128];
  if (ms_progress_format(line, sizeof line, label, 0, 0, 0) > 0) progress_emit(line, true);
}

void ms_progress_items(const char *label, const char *noun, uint32_t done, uint32_t total, uint32_t cached) {
  char line[128];
  if (ms_progress_format_items(line, sizeof line, label, noun, done, total, cached) > 0) {
    const bool important = done == 0 || done == total;
    progress_emit(line, important);
  }
}

void ms_progress_units(const char *label, uint32_t done, uint32_t total, uint32_t cached) {
  ms_progress_items(label, "units", done, total, cached);
}

void ms_progress_end(void) {
  uv_once(&progress_once, init_progress_lock);
  uv_mutex_lock(&progress_lock);
  if (progress_state.active && progress_state.drawn && progress_state.is_tty) {
    (void)fputs("\r\x1b[2K", stderr);
    (void)fflush(stderr);
  }
  progress_state.active = false;
  progress_state.drawn = false;
  progress_state.last_line[0] = '\0';
  uv_mutex_unlock(&progress_lock);
}
