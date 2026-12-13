/* @std/fs file watching: uv_fs_event handles on a dedicated loop thread. */
#define _POSIX_C_SOURCE 200809L
#include "base/cstr.h"
#include "runtime/std/fs_shared.h"

/* ---- File watching (uv_fs_event on dedicated loop thread) ---- */
enum { DEFAULT_EVENT_CAPACITY = 128, MAX_EVENT_CAPACITY = 1048576, MAX_DEPTH = 4096 };
typedef struct WatchEvent {
  MsString path;
  bool rename, rescan;
} WatchEvent;
typedef struct WatchRow {
  uv_fs_event_t handle;
  struct WatchRow *next;
  struct MsFsWatcher *owner;
  MsString path;
  bool is_directory, rescan;
} WatchRow;
typedef struct MsFsWatcher {
  _Atomic(uint64_t) token;
  uv_mutex_t lock;
  WatchEvent *queue;
  size_t head, count, capacity;
  MsString terminal_text, root;
  uv_loop_t loop;
  uv_async_t stop, rescan;
  uv_thread_t thread;
  WatchRow *rows;
  uint8_t terminal;
  bool recursive, closed, ended, lock_ready, ignore_overflow, rescan_overflow, loop_ready, stop_ready, rescan_ready,
      thread_started, ready;
} MsFsWatcher;
static void watcher_wake(MsFsWatcher *w) { ms_wake_slot_wake(&w->token); }
/* Parks on the armed `tok` up to `to`; false when cancelled. */
static bool watcher_wait(MsFsWatcher *w, uint64_t tok, int64_t to) {
  const uint32_t res = ms_token_park(tok, to);
  ms_wake_slot_disarm(&w->token, tok);
  return (res & MS_WAIT_CANCELLED) == 0;
}
static void set_terminal(MsFsWatcher *w, uint8_t st, const char *txt) {
  uv_mutex_lock(&w->lock);
  if (w->terminal == MS_STATUS_OK) {
    w->terminal = st;
    if (txt != NULL) w->terminal_text = ms_string_from_span(ms_span_of_text(txt));
  }
  uv_mutex_unlock(&w->lock);
  watcher_wake(w);
}
static void queue_event(MsFsWatcher *w, MsSpan path, bool rename) {
  uv_mutex_lock(&w->lock);
  for (size_t i = 0; i < w->count; i++) {
    const WatchEvent *ev = &w->queue[(w->head + i) % w->capacity];
    if (!ev->rescan && ev->rename == rename && ms_span_equal(ms_string_span(&ev->path), path)) {
      uv_mutex_unlock(&w->lock);
      return;
    }
  }
  if (w->count >= w->capacity) {
    if (w->rescan_overflow) {
      for (size_t i = 0; i < w->count; i++) ms_string_release(&w->queue[(w->head + i) % w->capacity].path);
      w->head = 0;
      w->count = 1;
      w->queue[0] = (WatchEvent){.path = ms_string_clone(&w->root), .rescan = true};
    } else if (!w->ignore_overflow && w->terminal == MS_STATUS_OK)
      w->terminal = MS_STATUS_LIMIT_EXCEEDED;
  } else {
    w->queue[(w->head + w->count) % w->capacity] = (WatchEvent){.path = ms_string_from_span(path), .rename = rename};
    w->count++;
  }
  uv_mutex_unlock(&w->lock);
  watcher_wake(w);
}
static void row_closed(uv_handle_t *h) {
  WatchRow *r = (WatchRow *)h;
  ms_string_release(&r->path);
  ms_free(r);
}
static void row_close(WatchRow *r) {
  uv_fs_event_stop(&r->handle);
  uv_close((uv_handle_t *)&r->handle, row_closed);
}
static int lstat_bytes(MsSpan path, uv_stat_t *out) {
  MsStackCStr t;
  const int c = ms_fs_stat_path(ms_stack_cstr_init(&t, path), false, out);
  ms_stack_cstr_free(&t);
  return c;
}
static void watch_event(uv_fs_event_t *handle, const char *filename, int events, int status);

static void tree_add(MsFsWatcher *w, MsSpan path, size_t depth, MsFail *fail) {
  uv_stat_t st;
  const int code = lstat_bytes(path, &st);
  if (code != 0) {
    ms_fail_uv(fail, code, "lstat", path);
    return;
  }
  const bool is_dir = ms_fs_is_directory(&st);
  if (depth > 0 && !is_dir) return;
  bool have = false;
  for (WatchRow *r = w->rows; r != NULL && !have; r = r->next) have = ms_span_equal(ms_string_span(&r->path), path);
  if (!have) {
    WatchRow *r = ms_alloc_zeroed(sizeof *r);
    r->path = ms_string_from_span(path);
    r->owner = w;
    r->is_directory = is_dir;
    MsStackCStr text;
    const char *text_c = ms_stack_cstr_init(&text, path);
    int rc = uv_fs_event_init(&w->loop, &r->handle);
    if (rc != 0) {
      ms_stack_cstr_free(&text);
      ms_string_release(&r->path);
      ms_free(r);
      ms_fail_uv(fail, rc, "watch", path);
      return;
    }
    rc = uv_fs_event_start(&r->handle, watch_event, text_c,
                           (ms_sys_fs_watch_recursive() && w->recursive && is_dir) ? UV_FS_EVENT_RECURSIVE : 0);
    ms_stack_cstr_free(&text);
    if (rc != 0) {
      uv_close((uv_handle_t *)&r->handle, row_closed);
      ms_fail_uv(fail, rc, "watch", path);
      return;
    }
    r->next = w->rows;
    w->rows = r;
  }
  if (!is_dir || !w->recursive || ms_sys_fs_watch_recursive() || depth > MAX_DEPTH) return;
  MsStackCStr dir_text;
  uv_fs_t req;
  const int sc = uv_fs_scandir(NULL, &req, ms_stack_cstr_init(&dir_text, path), 0, NULL);
  ms_stack_cstr_free(&dir_text);
  if (sc < 0) {
    ms_fail_uv(fail, sc, "open", path);
    uv_fs_req_cleanup(&req);
    return;
  }
  uv_dirent_t ent;
  while (!ms_fail_failed(fail) && uv_fs_scandir_next(&req, &ent) != UV_EOF) {
    MsStrBuild child = ms_strbuild_new();
    ms_path_join(path, ms_span_of_text(ent.name), &child);
    tree_add(w, ms_strbuild_span(&child), depth + 1, fail);
    ms_strbuild_free(&child);
  }
  uv_fs_req_cleanup(&req);
}
static void report_existing(MsFsWatcher *w, MsSpan directory, size_t depth) {
  if (depth > MAX_DEPTH) return;
  MsStackCStr dir_text;
  uv_fs_t req;
  const int sc = uv_fs_scandir(NULL, &req, ms_stack_cstr_init(&dir_text, directory), 0, NULL);
  ms_stack_cstr_free(&dir_text);
  if (sc < 0) {
    uv_fs_req_cleanup(&req);
    return;
  }
  uv_dirent_t ent;
  while (uv_fs_scandir_next(&req, &ent) != UV_EOF) {
    MsStrBuild child = ms_strbuild_new();
    ms_path_join(directory, ms_span_of_text(ent.name), &child);
    const MsSpan full = ms_strbuild_span(&child);
    if (ms_fs_text_ok(full)) {
      queue_event(w, full, true);
      uv_stat_t st;
      if (lstat_bytes(full, &st) == 0 && ms_fs_is_directory(&st)) report_existing(w, full, depth + 1);
    }
    ms_strbuild_free(&child);
  }
  uv_fs_req_cleanup(&req);
}
static void watch_event(uv_fs_event_t *handle, const char *filename, int events, int status) {
  WatchRow *row = (WatchRow *)handle;
  MsFsWatcher *w = row->owner;
  const bool dropped = filename == NULL && ms_sys_fs_watch_drops_batches() && (status == 0 || status == UV_UNKNOWN);
  if (status < 0 && !dropped) {
    set_terminal(w, MS_STATUS_FAILED, uv_strerror(status));
    return;
  }
  if (dropped) {
    queue_event(w, ms_string_span(&row->path), false);
    if (w->recursive && row->is_directory) {
      row->rescan = true;
      (void)uv_async_send(&w->rescan);
    }
    return;
  }
  const char *prefix = ms_sys_fs_watch_ready_prefix();
  if (filename != NULL && prefix[0] != '\0' && ms_span_starts_with_text(ms_span_of_text(filename), prefix)) {
    uv_mutex_lock(&w->lock);
    w->ready = true;
    uv_mutex_unlock(&w->lock);
    watcher_wake(w);
    return;
  }
  const MsSpan own = ms_string_span(&row->path);
  bool self = !row->is_directory || filename == NULL || filename[0] == '\0';
  if (!self && ms_sys_fs_watch_names_self() && ms_span_equal(ms_span_of_text(filename), ms_path_base(own))) {
    MsStrBuild c = ms_strbuild_new();
    uv_stat_t cst;
    ms_path_join(own, ms_path_base(own), &c);
    self = lstat_bytes(ms_strbuild_span(&c), &cst) != 0;
    ms_strbuild_free(&c);
  }
  MsStrBuild full_buf = ms_strbuild_new();
  if (self)
    ms_strbuild_append(&full_buf, own);
  else
    ms_path_join(own, ms_span_of_text(filename), &full_buf);
  const MsSpan full = ms_strbuild_span(&full_buf);
  if (!ms_fs_text_ok(full)) {
    ms_strbuild_free(&full_buf);
    set_terminal(w, MS_STATUS_UNSUPPORTED, NULL);
    return;
  }
  const bool rename = (events & UV_RENAME) != 0;
  uv_stat_t st;
  const bool exists = lstat_bytes(full, &st) == 0;
  bool fresh = rename && exists && w->recursive && ms_fs_is_directory(&st);
  if (rename && !ms_sys_fs_watch_recursive()) {
    if (!exists) {
      WatchRow **link = &w->rows;
      while (*link != NULL) {
        WatchRow *r = *link;
        const MsSpan rspan = ms_string_span(&r->path);
        if (ms_span_equal(rspan, full) ||
            (rspan.len > full.len && ms_span_starts_with(rspan, full) && ms_path_is_separator(rspan.ptr[full.len]))) {
          *link = r->next;
          row_close(r);
        } else
          link = &r->next;
      }
      fresh = false;
    } else if (fresh) {
      MsFail fail = ms_fail_new();
      tree_add(w, full, 1, &fail);
      fresh = !ms_fail_failed(&fail);
      if (ms_fail_failed(&fail) && fail.status != MS_STATUS_NOT_FOUND)
        set_terminal(w, fail.status,
                     fail.status == MS_STATUS_FAILED ? (const char *)ms_string_span(&fail.message).ptr : NULL);
      ms_fail_free(&fail);
    }
  }
  if (prefix[0] != '\0' && self && exists && row->is_directory && filename != NULL && filename[0] != '\0') {
    ms_strbuild_free(&full_buf);
    return;
  }
  queue_event(w, full, rename);
  if (fresh) report_existing(w, full, 0);
  if (self && !exists && ms_span_equal(ms_string_span(&w->root), full)) {
    uv_mutex_lock(&w->lock);
    w->ended = true;
    uv_mutex_unlock(&w->lock);
    watcher_wake(w);
  }
  ms_strbuild_free(&full_buf);
}
static void stop_closed(uv_handle_t *h) { (void)h; }
static void rescan_requested(uv_async_t *h) {
  MsFsWatcher *w = h->data;
  for (WatchRow *r = w->rows; r != NULL; r = r->next)
    if (r->rescan) {
      r->rescan = false;
      report_existing(w, ms_string_span(&r->path), 0);
    }
}
static void stop_requested(uv_async_t *h) {
  MsFsWatcher *w = h->data;
  WatchRow *r = w->rows;
  w->rows = NULL;
  while (r != NULL) {
    WatchRow *nx = r->next;
    row_close(r);
    r = nx;
  }
  if (w->stop_ready) {
    w->stop_ready = false;
    uv_close((uv_handle_t *)&w->stop, stop_closed);
  }
  if (w->rescan_ready) {
    w->rescan_ready = false;
    uv_close((uv_handle_t *)&w->rescan, stop_closed);
  }
}
static void watch_thread(void *arg) { (void)uv_run(&((MsFsWatcher *)arg)->loop, UV_RUN_DEFAULT); }
static void native_shutdown(MsFsWatcher *w) {
  if (w->thread_started) {
    (void)uv_async_send(&w->stop);
    uv_thread_join(&w->thread);
    w->thread_started = false;
  } else if (w->loop_ready) {
    uv_async_t dummy = {.data = w};
    stop_requested(&dummy);
    (void)uv_run(&w->loop, UV_RUN_DEFAULT);
  }
  if (w->loop_ready) {
    (void)uv_loop_close(&w->loop);
    w->loop_ready = false;
  }
}
void ms_fs_watch_free(void *handle) {
  if (handle == NULL) return;
  MsFsWatcher *w = (MsFsWatcher *)handle;
  native_shutdown(w);
  for (size_t i = 0; w->queue != NULL && i < w->count; i++)
    ms_string_release(&w->queue[(w->head + i) % w->capacity].path);
  ms_free(w->queue);
  ms_string_release(&w->terminal_text);
  ms_string_release(&w->root);
  if (w->lock_ready) uv_mutex_destroy(&w->lock);
  ms_free(w);
}
static void native_wait_ready(MsFsWatcher *w, MsSpan root) {
  enum { READY_TRIES = 50, READY_SLICE_NS = 100000000 };
  uv_stat_t st;
  if (lstat_bytes(root, &st) != 0 || !ms_fs_is_directory(&st)) return;
  MsStrBuild name = ms_strbuild_new(), path = ms_strbuild_new();
  ms_strbuild_append_text(&name, ms_sys_fs_watch_ready_prefix());
  ms_strbuild_append_u64(&name, (uint64_t)uv_os_getpid());
  ms_path_join(root, ms_strbuild_span(&name), &path);
  MsStackCStr text;
  const char *text_c = ms_stack_cstr_init(&text, ms_strbuild_span(&path));
  for (int i = 0; i < READY_TRIES; i++) {
    uv_fs_t req;
    const int fd = uv_fs_open(NULL, &req, text_c, UV_FS_O_CREAT | UV_FS_O_WRONLY, 0600, NULL);
    uv_fs_req_cleanup(&req);
    if (fd < 0) break;
    (void)uv_fs_close(NULL, &req, (uv_file)fd, NULL);
    uv_fs_req_cleanup(&req);
    uv_mutex_lock(&w->lock);
    const uint64_t tok = w->ready ? 0 : ms_wake_slot_arm(&w->token);
    uv_mutex_unlock(&w->lock);
    if (tok == 0 || !watcher_wait(w, tok, READY_SLICE_NS)) break;
  }
  uv_fs_t req;
  (void)uv_fs_unlink(NULL, &req, text_c, NULL);
  uv_fs_req_cleanup(&req);
  ms_stack_cstr_free(&text);
  ms_strbuild_free(&path);
  ms_strbuild_free(&name);
}
uint8_t msstd_fs_watch_native(const MsString *path, uint8_t recursive, uint8_t has_events, int64_t events,
                              const MsString *overflow, void **out, MsErr *err) {
  *out = NULL;
  MsFail fail = ms_fail_new();
  const MsSpan root = ms_string_span(path), ov = ms_string_span(overflow);
  const int64_t cap = has_events != 0 ? events : DEFAULT_EVENT_CAPACITY;
  if (root.len == 0 || cap <= 0 || cap > MAX_EVENT_CAPACITY ||
      (!ms_span_is_text(ov, "error") && !ms_span_is_text(ov, "ignore") && !ms_span_is_text(ov, "rescan"))) {
    ms_fail_status(&fail, MS_STATUS_INVALID_INPUT);
    return ms_fail_finish_at(&fail, root, err);
  }
  MsFsWatcher *w = ms_alloc_zeroed(sizeof *w);
  w->terminal_text = ms_string_empty();
  w->root = ms_string_from_span(root);
  w->lock_ready = uv_mutex_init(&w->lock) == 0;
  if (!w->lock_ready)
    ms_fail_text(&fail, "watch: cannot initialise");
  else {
    w->recursive = recursive != 0;
    w->capacity = (size_t)cap;
    w->ignore_overflow = ms_span_is_text(ov, "ignore");
    w->rescan_overflow = ms_span_is_text(ov, "rescan");
    w->queue = ms_alloc_zeroed(w->capacity * sizeof(WatchEvent));
    if (uv_loop_init(&w->loop) != 0)
      ms_fail_text(&fail, "watch: cannot create an event loop");
    else {
      w->loop_ready = true;
      w->stop.data = w;
      w->rescan.data = w;
      if (uv_async_init(&w->loop, &w->stop, stop_requested) != 0 ||
          uv_async_init(&w->loop, &w->rescan, rescan_requested) != 0)
        ms_fail_text(&fail, "watch: cannot create an event loop");
      else {
        w->stop_ready = true;
        w->rescan_ready = true;
        tree_add(w, root, 0, &fail);
        if (!ms_fail_failed(&fail)) {
          if (uv_thread_create(&w->thread, watch_thread, w) != 0)
            ms_fail_status(&fail, MS_STATUS_UNSUPPORTED);
          else {
            w->thread_started = true;
            if (ms_sys_fs_watch_ready_prefix()[0] != '\0') native_wait_ready(w, root);
          }
        }
      }
    }
  }
  if (ms_fail_failed(&fail))
    ms_fs_watch_free(w);
  else
    *out = w;
  return ms_fail_finish_at(&fail, root, err);
}
uint8_t ms_fs_watch_next(void *handle, MsFsEvent *out, MsErr *err) {
  *out = (MsFsEvent){0};
  MsFail fail = ms_fail_new();
  if (handle == NULL) {
    ms_fail_status(&fail, MS_STATUS_CLOSED);
    return ms_fail_finish(&fail, err);
  }
  MsFsWatcher *w = (MsFsWatcher *)handle;
  for (;;) {
    uv_mutex_lock(&w->lock);
    if (w->closed) {
      uv_mutex_unlock(&w->lock);
      ms_fail_status(&fail, MS_STATUS_CLOSED);
      return ms_fail_finish(&fail, err);
    }
    if (w->terminal != MS_STATUS_OK) {
      const uint8_t st = w->terminal;
      MsString text = w->terminal_text;
      w->terminal = MS_STATUS_OK;
      w->terminal_text = ms_string_empty();
      uv_mutex_unlock(&w->lock);
      if (st == MS_STATUS_FAILED) {
        fail.status = MS_STATUS_FAILED;
        fail.message = ms_string_is_empty(&text) ? ms_string_from_span(ms_span_of_text("watch failed")) : text;
      } else {
        ms_fail_status(&fail, st);
        ms_string_release(&text);
      }
      return ms_fail_finish(&fail, err);
    }
    if (w->count > 0) {
      WatchEvent ev = w->queue[w->head];
      w->head = (w->head + 1) % w->capacity;
      w->count--;
      uv_mutex_unlock(&w->lock);
      const MsSpan path = ms_string_span(&ev.path);
      uint8_t *copy = path.len > 0 ? ms_alloc(path.len) : NULL;
      if (path.len > 0) memcpy(copy, path.ptr, path.len);
      *out = (MsFsEvent){
          .path = copy, .path_len = path.len, .path_cap = path.len, .kind = ev.rescan ? 2 : (ev.rename ? 1 : 0)};
      ms_string_release(&ev.path);
      ms_fail_free(&fail);
      ms_err_set(err, ms_string_empty());
      return MS_STATUS_OK;
    }
    if (w->ended) {
      uv_mutex_unlock(&w->lock);
      ms_fail_free(&fail);
      ms_err_set(err, ms_string_empty());
      return MS_STATUS_NONE;
    }
    const uint64_t tok = ms_wake_slot_arm(&w->token);
    uv_mutex_unlock(&w->lock);
    if (ms_fail_poll_cancel(&fail) || ms_task_read_limit_passed()) {
      const bool lim = ms_task_read_limit_passed() && !ms_fail_failed(&fail);
      ms_wake_slot_disarm(&w->token, tok);
      if (lim) ms_fail_status(&fail, MS_STATUS_TIMED_OUT);
      return ms_fail_finish(&fail, err);
    }
    if (!watcher_wait(w, tok, -1)) {
      ms_fail_text(&fail, "cancelled");
      return ms_fail_finish(&fail, err);
    }
  }
}
void msstd_fs_watch_close(void *handle) {
  if (handle == NULL) return;
  MsFsWatcher *w = (MsFsWatcher *)handle;
  if (w->closed) return;
  if (w->lock_ready) {
    uv_mutex_lock(&w->lock);
    w->closed = true;
    uv_mutex_unlock(&w->lock);
  } else
    w->closed = true;
  watcher_wake(w);
  native_shutdown(w);
}
