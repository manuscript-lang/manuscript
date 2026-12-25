/* @std/fs file watching: uv_fs_event handles on the shared ms_service_loop. */
#define _POSIX_C_SOURCE 200809L
#include "base/cstr.h"
#include "runtime/io/io.h"
#include "runtime/std/fs_shared.h"

/* ---- File watching (uv_fs_event on shared service loop) ---- */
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
  bool is_directory;
} WatchRow;
typedef struct MsFsWatcher {
  _Atomic(uint64_t) token;
  uv_mutex_t lock;
  WatchEvent *queue;
  size_t head, count, capacity;
  size_t *ev_buckets, ev_cap, ev_used;
  MsString terminal_text, root;
  WatchRow *rows;
  WatchRow **row_buckets;
  size_t row_cap, row_len;
  size_t active_rows;
  MsServiceOp *stop_op;
  uint8_t terminal;
  bool recursive, closed, ended, lock_ready, ignore_overflow, rescan_overflow, started, ready;
} MsFsWatcher;
static uint64_t watch_span_hash(MsSpan s) {
  uint64_t h = 14695981039346656037ULL;
  for (size_t i = 0; i < s.len; i++) h = (h ^ (uint64_t)s.ptr[i]) * 1099511628211ULL;
  return h;
}
static uint64_t ev_key_hash(MsSpan path, bool rename) {
  return watch_span_hash(path) ^ (rename ? 0x9e3779b97f4a7c15ULL : 0ULL);
}
static void ev_hash_clear(MsFsWatcher *w) {
  if (w->ev_buckets != NULL && w->ev_cap > 0) __builtin_memset(w->ev_buckets, 0, w->ev_cap * sizeof(size_t));
  w->ev_used = 0;
}
static void ev_hash_rebuild(MsFsWatcher *w) {
  size_t cap = 16;
  while (cap < w->count * 2 + 8) cap *= 2;
  ms_free(w->ev_buckets);
  w->ev_buckets = ms_alloc_zeroed(cap * sizeof(size_t));
  w->ev_cap = cap;
  w->ev_used = 0;
  const size_t mask = cap - 1;
  for (size_t i = 0; i < w->count; i++) {
    const size_t slot = (w->head + i) % w->capacity;
    const WatchEvent *ev = &w->queue[slot];
    if (ev->rescan) continue;
    size_t idx = (size_t)ev_key_hash(ms_string_span(&ev->path), ev->rename) & mask;
    while (w->ev_buckets[idx] != 0) idx = (idx + 1) & mask;
    w->ev_buckets[idx] = slot + 1;
    w->ev_used++;
  }
}
static bool ev_hash_has(const MsFsWatcher *w, MsSpan path, bool rename) {
  if (w->ev_cap == 0 || w->count == 0) return false;
  const size_t mask = w->ev_cap - 1;
  size_t idx = (size_t)ev_key_hash(path, rename) & mask;
  for (;;) {
    const size_t entry = w->ev_buckets[idx];
    if (entry == 0) return false;
    if (entry != SIZE_MAX) {
      const WatchEvent *ev = &w->queue[entry - 1];
      if (!ev->rescan && ev->rename == rename && ms_span_equal(ms_string_span(&ev->path), path)) return true;
    }
    idx = (idx + 1) & mask;
  }
}
static void ev_hash_insert(MsFsWatcher *w, size_t slot) {
  if (w->ev_cap == 0 || (w->ev_used + 1) * 4 > w->ev_cap * 3) {
    ev_hash_rebuild(w);
    return;
  }
  const WatchEvent *ev = &w->queue[slot];
  const size_t mask = w->ev_cap - 1;
  size_t idx = (size_t)ev_key_hash(ms_string_span(&ev->path), ev->rename) & mask;
  while (w->ev_buckets[idx] != 0 && w->ev_buckets[idx] != SIZE_MAX) idx = (idx + 1) & mask;
  if (w->ev_buckets[idx] == 0) w->ev_used++;
  w->ev_buckets[idx] = slot + 1;
}
static void ev_hash_remove(MsFsWatcher *w, size_t slot, MsSpan path, bool rename) {
  if (w->count == 0) {
    ev_hash_clear(w);
    return;
  }
  if (w->ev_cap == 0) return;
  const size_t mask = w->ev_cap - 1;
  size_t idx = (size_t)ev_key_hash(path, rename) & mask;
  for (;;) {
    const size_t entry = w->ev_buckets[idx];
    if (entry == 0) return;
    if (entry == slot + 1) {
      w->ev_buckets[idx] = SIZE_MAX;
      return;
    }
    idx = (idx + 1) & mask;
  }
}
static void row_hash_rebuild(MsFsWatcher *w) {
  size_t n = 0;
  for (WatchRow *r = w->rows; r != NULL; r = r->next) n++;
  if (n == 0) {
    ms_free(w->row_buckets);
    w->row_buckets = NULL;
    w->row_cap = 0;
    w->row_len = 0;
    return;
  }
  size_t cap = 16;
  while (cap < n * 2 + 8) cap *= 2;
  ms_free(w->row_buckets);
  w->row_buckets = ms_alloc_zeroed(cap * sizeof(WatchRow *));
  w->row_cap = cap;
  w->row_len = 0;
  const size_t mask = cap - 1;
  for (WatchRow *r = w->rows; r != NULL; r = r->next) {
    size_t idx = (size_t)watch_span_hash(ms_string_span(&r->path)) & mask;
    while (w->row_buckets[idx] != NULL) idx = (idx + 1) & mask;
    w->row_buckets[idx] = r;
    w->row_len++;
  }
}
static bool row_hash_has(const MsFsWatcher *w, MsSpan path) {
  if (w->row_cap == 0) return false;
  const size_t mask = w->row_cap - 1;
  size_t idx = (size_t)watch_span_hash(path) & mask;
  while (w->row_buckets[idx] != NULL) {
    if (ms_span_equal(ms_string_span(&w->row_buckets[idx]->path), path)) return true;
    idx = (idx + 1) & mask;
  }
  return false;
}
static void row_hash_insert(MsFsWatcher *w, WatchRow *r) {
  if (w->row_cap == 0 || (w->row_len + 1) * 4 > w->row_cap * 3) {
    row_hash_rebuild(w);
    return;
  }
  const size_t mask = w->row_cap - 1;
  size_t idx = (size_t)watch_span_hash(ms_string_span(&r->path)) & mask;
  while (w->row_buckets[idx] != NULL) idx = (idx + 1) & mask;
  w->row_buckets[idx] = r;
  w->row_len++;
}
static void watcher_wake(MsFsWatcher *w) { ms_wake_slot_wake(&w->token); }
/* Parks on the armed `tok` up to `to`; false when cancelled. */
static bool watcher_wait(MsFsWatcher *w, uint64_t tok, int64_t to) {
  const uint32_t res = ms_token_park(tok, to);
  ms_wake_slot_disarm(&w->token, tok);
  return (res & MS_WAIT_CANCELLED) == 0;
}
static void set_terminal(MsFsWatcher *w, uint8_t st, MsSpan txt) {
  uv_mutex_lock(&w->lock);
  if (w->terminal == MS_STATUS_OK) {
    w->terminal = st;
    if (txt.len > 0) w->terminal_text = ms_string_from_span(txt);
  }
  uv_mutex_unlock(&w->lock);
  watcher_wake(w);
}
static void queue_event(MsFsWatcher *w, MsSpan path, bool rename) {
  uv_mutex_lock(&w->lock);
  if (ev_hash_has(w, path, rename)) {
    uv_mutex_unlock(&w->lock);
    return;
  }
  if (w->count >= w->capacity) {
    if (w->rescan_overflow) {
      for (size_t i = 0; i < w->count; i++) ms_string_release(&w->queue[(w->head + i) % w->capacity].path);
      w->head = 0;
      w->count = 1;
      w->queue[0] = (WatchEvent){.path = ms_string_clone(&w->root), .rescan = true};
      ev_hash_clear(w);
    } else if (!w->ignore_overflow && w->terminal == MS_STATUS_OK)
      w->terminal = MS_STATUS_LIMIT_EXCEEDED;
  } else {
    const size_t slot = (w->head + w->count) % w->capacity;
    w->queue[slot] = (WatchEvent){.path = ms_string_from_span(path), .rename = rename};
    w->count++;
    ev_hash_insert(w, slot);
  }
  uv_mutex_unlock(&w->lock);
  watcher_wake(w);
}
static void row_closed(uv_handle_t *h) {
  WatchRow *r = (WatchRow *)h;
  MsFsWatcher *w = r->owner;
  ms_string_release(&r->path);
  ms_free(r);
  if (--w->active_rows == 0 && w->stop_op != NULL) {
    MsServiceOp *op = w->stop_op;
    w->stop_op = NULL;
    ms_service_op_done(op, 0);
  }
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

static uint8_t tree_add(MsFsWatcher *w, MsSpan path, size_t depth, MsSpan detail, MsErr *err) {
  uv_stat_t st;
  const int code = lstat_bytes(path, &st);
  if (code != 0) return ms_std_uv_at(code, "lstat", path, detail, err);
  const bool is_dir = ms_fs_is_directory(&st);
  if (depth > 0 && !is_dir) return MS_STATUS_OK;
  if (!row_hash_has(w, path)) {
    WatchRow *r = ms_alloc_zeroed(sizeof *r);
    r->path = ms_string_from_span(path);
    r->owner = w;
    r->is_directory = is_dir;
    MsStackCStr text;
    const char *text_c = ms_stack_cstr_init(&text, path);
    int rc = uv_fs_event_init((uv_loop_t *)ms_service_loop(), &r->handle);
    if (rc != 0) {
      ms_stack_cstr_free(&text);
      ms_string_release(&r->path);
      ms_free(r);
      return ms_std_uv_at(rc, "watch", path, detail, err);
    }
    w->active_rows++;
    rc = uv_fs_event_start(&r->handle, watch_event, text_c,
                           (ms_sys_fs_watch_recursive() && w->recursive && is_dir) ? UV_FS_EVENT_RECURSIVE : 0);
    ms_stack_cstr_free(&text);
    if (rc != 0) {
      uv_close((uv_handle_t *)&r->handle, row_closed);
      return ms_std_uv_at(rc, "watch", path, detail, err);
    }
    r->next = w->rows;
    w->rows = r;
    row_hash_insert(w, r);
  }
  if (!is_dir || !w->recursive || ms_sys_fs_watch_recursive() || depth > MAX_DEPTH) return MS_STATUS_OK;
  MsStackCStr dir_text;
  uv_fs_t req;
  const int sc = uv_fs_scandir(NULL, &req, ms_stack_cstr_init(&dir_text, path), 0, NULL);
  ms_stack_cstr_free(&dir_text);
  if (sc < 0) {
    uv_fs_req_cleanup(&req);
    return ms_std_uv_at(sc, "open", path, detail, err);
  }
  uv_dirent_t ent;
  uint8_t status = MS_STATUS_OK;
  while (status == MS_STATUS_OK && uv_fs_scandir_next(&req, &ent) != UV_EOF) {
    MsStrBuild child = ms_strbuild_new();
    ms_path_join(path, ms_span_of_text(ent.name), &child);
    status = tree_add(w, ms_strbuild_span(&child), depth + 1, detail, err);
    ms_strbuild_free(&child);
  }
  uv_fs_req_cleanup(&req);
  return status;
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
    set_terminal(w, MS_STATUS_FAILED, ms_span_of_text(uv_strerror(status)));
    return;
  }
  if (dropped) {
    queue_event(w, ms_string_span(&row->path), false);
    if (w->recursive && row->is_directory) report_existing(w, ms_string_span(&row->path), 0);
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
    set_terminal(w, MS_STATUS_UNSUPPORTED, ms_span_of(NULL, 0));
    return;
  }
  const bool rename = (events & UV_RENAME) != 0;
  uv_stat_t st;
  const bool exists = lstat_bytes(full, &st) == 0;
  bool fresh = rename && exists && w->recursive && ms_fs_is_directory(&st);
  if (rename && !ms_sys_fs_watch_recursive()) {
    if (!exists) {
      bool removed = false;
      WatchRow **link = &w->rows;
      while (*link != NULL) {
        WatchRow *r = *link;
        const MsSpan rspan = ms_string_span(&r->path);
        if (ms_span_equal(rspan, full) ||
            (rspan.len > full.len && ms_span_starts_with(rspan, full) && ms_path_is_separator(rspan.ptr[full.len]))) {
          *link = r->next;
          row_close(r);
          removed = true;
        } else
          link = &r->next;
      }
      if (removed) row_hash_rebuild(w);
      fresh = false;
    } else if (fresh) {
      MsErr werr = {0};
      const uint8_t wst = tree_add(w, full, 1, ms_span_of(NULL, 0), &werr);
      fresh = wst == MS_STATUS_OK;
      if (wst != MS_STATUS_OK && wst != MS_STATUS_NOT_FOUND)
        set_terminal(w, wst, wst == MS_STATUS_FAILED ? ms_span_of(werr.text, werr.len) : ms_span_of(NULL, 0));
      ms_err_release(&werr);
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
typedef struct {
  MsServiceOp op;
  MsFsWatcher *w;
  MsSpan root;
  MsErr *err;
} WatchOp;
static void watch_start_op(MsServiceOp *base) {
  WatchOp *op = (WatchOp *)base;
  const uint8_t st = tree_add(op->w, op->root, 0, op->root, op->err);
  ms_service_op_done(base, (int)st);
}
static void watch_stop_op(MsServiceOp *base) {
  WatchOp *op = (WatchOp *)base;
  MsFsWatcher *w = op->w;
  WatchRow *r = w->rows;
  w->rows = NULL;
  while (r != NULL) {
    WatchRow *nx = r->next;
    row_close(r);
    r = nx;
  }
  if (w->active_rows == 0)
    ms_service_op_done(base, 0);
  else
    w->stop_op = base;
}
static void native_shutdown(MsFsWatcher *w) {
  if (!w->started) return;
  w->started = false;
  WatchOp *op = ms_service_op_new(sizeof *op, watch_stop_op);
  op->w = w;
  (void)ms_service_run_sync(&op->op);
}
void ms_fs_watch_free(void *handle) {
  if (handle == NULL) return;
  MsFsWatcher *w = (MsFsWatcher *)handle;
  if (!w->closed) {
    if (w->lock_ready) {
      uv_mutex_lock(&w->lock);
      w->closed = true;
      uv_mutex_unlock(&w->lock);
    } else
      w->closed = true;
    watcher_wake(w);
  }
  native_shutdown(w);
  for (size_t i = 0; w->queue != NULL && i < w->count; i++)
    ms_string_release(&w->queue[(w->head + i) % w->capacity].path);
  ms_free(w->queue);
  ms_free(w->ev_buckets);
  ms_free(w->row_buckets);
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
  const MsSpan root = ms_string_span(path), ov = ms_string_span(overflow);
  const int64_t cap = has_events != 0 ? events : DEFAULT_EVENT_CAPACITY;
  if (root.len == 0 || cap <= 0 || cap > MAX_EVENT_CAPACITY ||
      (!ms_span_is_text(ov, "error") && !ms_span_is_text(ov, "ignore") && !ms_span_is_text(ov, "rescan")))
    return ms_std_status_at(MS_STATUS_INVALID_INPUT, root, err);
  MsFsWatcher *w = ms_alloc_zeroed(sizeof *w);
  w->terminal_text = ms_string_empty();
  w->root = ms_string_from_span(root);
  w->lock_ready = uv_mutex_init(&w->lock) == 0;
  uint8_t st = MS_STATUS_OK;
  if (!w->lock_ready)
    st = ms_std_text("watch: cannot initialise", err);
  else {
    w->recursive = recursive != 0;
    w->capacity = (size_t)cap;
    w->ignore_overflow = ms_span_is_text(ov, "ignore");
    w->rescan_overflow = ms_span_is_text(ov, "rescan");
    w->queue = ms_alloc_zeroed(w->capacity * sizeof(WatchEvent));
    w->started = true;
    WatchOp *op = ms_service_op_new(sizeof *op, watch_start_op);
    op->w = w;
    op->root = root;
    op->err = err;
    st = (uint8_t)ms_service_run_sync(&op->op);
    if (st == MS_STATUS_OK && ms_sys_fs_watch_ready_prefix()[0] != '\0') native_wait_ready(w, root);
  }
  if (st != MS_STATUS_OK) {
    ms_fs_watch_free(w);
    return st;
  }
  *out = w;
  return ms_std_status(MS_STATUS_OK, err);
}
uint8_t ms_fs_watch_next(void *handle, MsFsEvent *out, MsErr *err) {
  *out = (MsFsEvent){0};
  if (handle == NULL) return ms_std_status(MS_STATUS_CLOSED, err);
  MsFsWatcher *w = (MsFsWatcher *)handle;
  for (;;) {
    uv_mutex_lock(&w->lock);
    if (w->closed) {
      uv_mutex_unlock(&w->lock);
      return ms_std_status(MS_STATUS_CLOSED, err);
    }
    if (w->terminal != MS_STATUS_OK) {
      const uint8_t st = w->terminal;
      MsString text = w->terminal_text;
      w->terminal = MS_STATUS_OK;
      w->terminal_text = ms_string_empty();
      uv_mutex_unlock(&w->lock);
      if (ms_std_cancelled()) {
        ms_string_release(&text);
        *err = (MsErr){0};
        return MS_STATUS_CANCELLED;
      }
      if (st == MS_STATUS_FAILED) {
        if (ms_string_is_empty(&text)) {
          ms_string_release(&text);
          ms_err_set_span(err, ms_span_of_text("watch failed"));
        } else
          ms_err_set(err, text);
        return MS_STATUS_FAILED;
      }
      ms_string_release(&text);
      return ms_std_status(st, err);
    }
    if (w->count > 0) {
      const size_t slot = w->head;
      WatchEvent ev = w->queue[slot];
      w->head = (w->head + 1) % w->capacity;
      w->count--;
      if (!ev.rescan) ev_hash_remove(w, slot, ms_string_span(&ev.path), ev.rename);
      uv_mutex_unlock(&w->lock);
      *out = (MsFsEvent){.path = ms_bytes_from_span(ms_string_span(&ev.path)),
                         .kind = ev.rescan ? 2 : (ev.rename ? 1 : 0)};
      ms_string_release(&ev.path);
      return ms_std_status(MS_STATUS_OK, err);
    }
    if (w->ended) {
      uv_mutex_unlock(&w->lock);
      *err = (MsErr){0};
      return MS_STATUS_NONE;
    }
    const uint64_t tok = ms_wake_slot_arm(&w->token);
    uv_mutex_unlock(&w->lock);
    if (ms_std_cancelled() || ms_task_read_limit_passed()) {
      const bool canc = ms_std_cancelled();
      ms_wake_slot_disarm(&w->token, tok);
      return canc ? ms_std_text("cancelled", err) : ms_std_status(MS_STATUS_TIMED_OUT, err);
    }
    if (!watcher_wait(w, tok, -1)) return ms_std_text("cancelled", err);
  }
}
