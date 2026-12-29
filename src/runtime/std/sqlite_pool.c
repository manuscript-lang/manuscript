/* runtime/std/sqlite_pool.c: WAL reader/writer SQLite connection pool with cooperative scheduler parking. */
#define _POSIX_C_SOURCE 200809L
#include "runtime/std/sqlite_internal.h"

#include <limits.h>

#include "base/alloc.h"
#include "base/cstr.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/std/fail.h"

typedef struct PoolWaiter {
  uint64_t token;
  MsSqliteDb *granted;
  bool done;
  struct PoolWaiter *next;
} PoolWaiter;

typedef struct MsSqlitePool {
  uv_mutex_t lock;
  MsSqliteDb *writer;
  bool writer_busy;
  PoolWaiter *writer_head;
  PoolWaiter *writer_tail;
  MsSqliteDb **readers;
  bool *reader_busy;
  size_t reader_count;
  PoolWaiter *reader_head;
  PoolWaiter *reader_tail;
  bool closed;
} MsSqlitePool;

static void waiter_push(PoolWaiter **head, PoolWaiter **tail, PoolWaiter *w) {
  w->next = NULL;
  if (*tail != NULL)
    (*tail)->next = w;
  else
    *head = w;
  *tail = w;
}

static PoolWaiter *waiter_pop(PoolWaiter **head, PoolWaiter **tail) {
  PoolWaiter *w = *head;
  if (w == NULL) return NULL;
  *head = w->next;
  if (*head == NULL) *tail = NULL;
  w->next = NULL;
  return w;
}

static bool waiter_remove(PoolWaiter **head, PoolWaiter **tail, PoolWaiter *target) {
  PoolWaiter *prev = NULL;
  for (PoolWaiter *cur = *head; cur != NULL; prev = cur, cur = cur->next) {
    if (cur == target) {
      if (prev != NULL)
        prev->next = cur->next;
      else
        *head = cur->next;
      if (*tail == cur) *tail = prev;
      cur->next = NULL;
      return true;
    }
  }
  return false;
}

static void wake_all_closed(PoolWaiter **head, PoolWaiter **tail) {
  for (PoolWaiter *w = waiter_pop(head, tail); w != NULL; w = waiter_pop(head, tail)) {
    w->granted = NULL;
    w->done = true;
    ms_token_post_remote(w->token);
  }
}

typedef struct PoolOpenJob {
  const char *path;
  size_t max_readers;
  bool uri;
  bool wal;
  bool foreign_keys;
  int busy_timeout_ms;
  MsSqliteDb *writer;
  MsSqliteDb **readers;
  size_t opened_readers;
  uint8_t status;
  MsErr err;
} PoolOpenJob;

static void pool_open_job_run(void *data) {
  PoolOpenJob *j = data;
  int wflags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
  int rflags = SQLITE_OPEN_READONLY;
  if (j->uri) {
    wflags |= SQLITE_OPEN_URI;
    rflags |= SQLITE_OPEN_URI;
  }
  sqlite3 *wraw = NULL;
  j->status = ms_sqlite_open_raw_sync(j->path, wflags, j->wal, j->foreign_keys, false, false, j->busy_timeout_ms, &wraw,
                                      &j->err);
  if (j->status != MS_STATUS_OK) return;
  j->writer = ms_sqlite_wrap_db(wraw, true);

  j->readers = ms_alloc_zeroed(j->max_readers * sizeof(MsSqliteDb *));
  for (size_t i = 0; i < j->max_readers; i++) {
    sqlite3 *rraw = NULL;
    j->status = ms_sqlite_open_raw_sync(j->path, rflags, false, j->foreign_keys, false, true, j->busy_timeout_ms, &rraw,
                                        &j->err);
    if (j->status != MS_STATUS_OK) {
      for (size_t k = 0; k < j->opened_readers; k++) ms_sqlite_db_free(j->readers[k]);
      ms_free(j->readers);
      j->readers = NULL;
      ms_sqlite_db_free(j->writer);
      j->writer = NULL;
      return;
    }
    j->readers[i] = ms_sqlite_wrap_db(rraw, true);
    j->opened_readers++;
  }
  j->status = MS_STATUS_OK;
}

uint8_t msstd_sqlite_pool_open(const MsString *path, int64_t max_readers, uint8_t uri, uint8_t wal,
                               uint8_t foreign_keys, int64_t busy_timeout_ms, void **out, MsErr *err) {
  *out = NULL;
  const MsSpan span = ms_string_span(path);
  if (span.len == 0 || ms_sqlite_has_nul(span))
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite pool: path is empty or contains NUL byte", err);
  if (ms_sqlite_is_memory_path(span, uri != 0))
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT,
                              "sqlite pool: requires a file-backed database path (not :memory:)", err);
  if (max_readers < 1 || max_readers > 64)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite pool: max_readers must be between 1 and 64", err);
  if (busy_timeout_ms < 0 || busy_timeout_ms > INT_MAX)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite pool: busy_timeout out of range", err);

  MsStackCStr cpath;
  PoolOpenJob j = {
      .path = ms_stack_cstr_init(&cpath, span),
      .max_readers = (size_t)max_readers,
      .uri = uri != 0,
      .wal = wal != 0,
      .foreign_keys = foreign_keys != 0,
      .busy_timeout_ms = (int)busy_timeout_ms,
  };
  uint8_t st = MS_STATUS_OK;
  const bool ran = ms_sqlite_run(true, pool_open_job_run, &j, err, &st);
  ms_stack_cstr_free(&cpath);
  if (!ran) {
    ms_err_release(&j.err);
    for (size_t k = 0; k < j.opened_readers; k++) ms_sqlite_db_free(j.readers[k]);
    ms_free(j.readers);
    ms_sqlite_db_free(j.writer);
    return st;
  }
  if (j.status != MS_STATUS_OK) {
    if (err != NULL)
      *err = j.err;
    else
      ms_err_release(&j.err);
    return j.status;
  }
  MsSqlitePool *p = ms_alloc_zeroed(sizeof *p);
  (void)uv_mutex_init(&p->lock);
  p->writer = j.writer;
  p->readers = j.readers;
  p->reader_count = j.opened_readers;
  p->reader_busy = ms_alloc_zeroed(j.opened_readers * sizeof(bool));
  *out = p;
  return MS_STATUS_OK;
}

static void reset_pooled_conn(MsSqliteDb *db) {
  if (db == NULL) return;
  uv_mutex_lock(&db->lock);
  if (!db->closed && db->db != NULL && sqlite3_get_autocommit(db->db) == 0)
    (void)sqlite3_exec(db->db, "ROLLBACK", NULL, NULL, NULL);
  uv_mutex_unlock(&db->lock);
}

static void release_reader_locked(MsSqlitePool *p, MsSqliteDb *db) {
  if (db == NULL) return;
  PoolWaiter *next = waiter_pop(&p->reader_head, &p->reader_tail);
  if (next != NULL && !p->closed) {
    next->granted = db;
    next->done = true;
    ms_token_post_remote(next->token);
    return;
  }
  if (next != NULL) {
    next->granted = NULL;
    next->done = true;
    ms_token_post_remote(next->token);
  }
  for (size_t i = 0; i < p->reader_count; i++) {
    if (p->readers[i] == db) {
      p->reader_busy[i] = false;
      return;
    }
  }
}

static void release_writer_locked(MsSqlitePool *p, MsSqliteDb *db) {
  if (db == NULL) return;
  PoolWaiter *next = waiter_pop(&p->writer_head, &p->writer_tail);
  if (next != NULL && !p->closed) {
    next->granted = db;
    next->done = true;
    ms_token_post_remote(next->token);
    return;
  }
  if (next != NULL) {
    next->granted = NULL;
    next->done = true;
    ms_token_post_remote(next->token);
  }
  p->writer_busy = false;
}

uint8_t msstd_sqlite_pool_acquire_reader(void *pool_h, void **db_out, MsErr *err) {
  *db_out = NULL;
  if (ms_std_cancelled()) return MS_STATUS_CANCELLED;
  MsSqlitePool *p = pool_h;
  if (p == NULL) return MS_STATUS_CLOSED;

  uv_mutex_lock(&p->lock);
  if (p->closed) {
    uv_mutex_unlock(&p->lock);
    return MS_STATUS_CLOSED;
  }
  for (size_t i = 0; i < p->reader_count; i++) {
    if (!p->reader_busy[i]) {
      p->reader_busy[i] = true;
      *db_out = p->readers[i];
      uv_mutex_unlock(&p->lock);
      return MS_STATUS_OK;
    }
  }
  const uint64_t tok = ms_sched_can_park() ? ms_token_new(MS_TOKEN_REMOTE) : 0;
  if (tok == 0) {
    uv_mutex_unlock(&p->lock);
    return ms_sqlite_fail_msg(MS_STATUS_BUSY, "sqlite pool: all reader connections are busy", err);
  }
  PoolWaiter w = {.token = tok};
  waiter_push(&p->reader_head, &p->reader_tail, &w);
  uv_mutex_unlock(&p->lock);

  const uint32_t got = ms_token_park(w.token, -1);
  uv_mutex_lock(&p->lock);
  const bool was_queued = !w.done && waiter_remove(&p->reader_head, &p->reader_tail, &w);
  MsSqliteDb *granted = w.granted;
  if ((got & MS_WAIT_CANCELLED) != 0) {
    if (!was_queued && granted != NULL) release_reader_locked(p, granted);
    uv_mutex_unlock(&p->lock);
    ms_token_free(w.token);
    return MS_STATUS_CANCELLED;
  }
  if (granted == NULL || p->closed) {
    if (granted != NULL) release_reader_locked(p, granted);
    uv_mutex_unlock(&p->lock);
    ms_token_free(w.token);
    return MS_STATUS_CLOSED;
  }
  uv_mutex_unlock(&p->lock);
  ms_token_free(w.token);
  *db_out = granted;
  return MS_STATUS_OK;
}

void ms_sqlite_pool_release_reader(void *pool_h, void *db_h) {
  MsSqlitePool *p = pool_h;
  if (p == NULL || db_h == NULL) return;
  reset_pooled_conn(db_h);
  uv_mutex_lock(&p->lock);
  release_reader_locked(p, db_h);
  uv_mutex_unlock(&p->lock);
}

uint8_t msstd_sqlite_pool_acquire_writer(void *pool_h, void **db_out, MsErr *err) {
  *db_out = NULL;
  if (ms_std_cancelled()) return MS_STATUS_CANCELLED;
  MsSqlitePool *p = pool_h;
  if (p == NULL) return MS_STATUS_CLOSED;

  uv_mutex_lock(&p->lock);
  if (p->closed) {
    uv_mutex_unlock(&p->lock);
    return MS_STATUS_CLOSED;
  }
  if (!p->writer_busy) {
    p->writer_busy = true;
    *db_out = p->writer;
    uv_mutex_unlock(&p->lock);
    return MS_STATUS_OK;
  }
  const uint64_t tok = ms_sched_can_park() ? ms_token_new(MS_TOKEN_REMOTE) : 0;
  if (tok == 0) {
    uv_mutex_unlock(&p->lock);
    return ms_sqlite_fail_msg(MS_STATUS_BUSY, "sqlite pool: writer connection is busy", err);
  }
  PoolWaiter w = {.token = tok};
  waiter_push(&p->writer_head, &p->writer_tail, &w);
  uv_mutex_unlock(&p->lock);

  const uint32_t got = ms_token_park(w.token, -1);
  uv_mutex_lock(&p->lock);
  const bool was_queued = !w.done && waiter_remove(&p->writer_head, &p->writer_tail, &w);
  MsSqliteDb *granted = w.granted;
  if ((got & MS_WAIT_CANCELLED) != 0) {
    if (!was_queued && granted != NULL) release_writer_locked(p, granted);
    uv_mutex_unlock(&p->lock);
    ms_token_free(w.token);
    return MS_STATUS_CANCELLED;
  }
  if (granted == NULL || p->closed) {
    if (granted != NULL) release_writer_locked(p, granted);
    uv_mutex_unlock(&p->lock);
    ms_token_free(w.token);
    return MS_STATUS_CLOSED;
  }
  uv_mutex_unlock(&p->lock);
  ms_token_free(w.token);
  *db_out = granted;
  return MS_STATUS_OK;
}

void ms_sqlite_pool_release_writer(void *pool_h, void *db_h) {
  MsSqlitePool *p = pool_h;
  if (p == NULL || db_h == NULL) return;
  reset_pooled_conn(db_h);
  uv_mutex_lock(&p->lock);
  release_writer_locked(p, db_h);
  uv_mutex_unlock(&p->lock);
}

uint8_t msstd_sqlite_pool_set_read_policy(void *pool_h, uint8_t read_only, const MsList *allowed_tables,
                                          uint8_t allow_pragma, uint8_t allow_attach, uint8_t allow_temp,
                                          uint8_t allow_ddl, const MsList *allowed_functions, MsErr *err) {
  MsSqlitePool *p = pool_h;
  if (p == NULL) return MS_STATUS_CLOSED;
  uv_mutex_lock(&p->lock);
  if (p->closed) {
    uv_mutex_unlock(&p->lock);
    return MS_STATUS_CLOSED;
  }
  for (size_t i = 0; i < p->reader_count; i++) {
    const uint8_t st = msstd_sqlite_set_policy(p->readers[i], read_only, allowed_tables, allow_pragma, allow_attach,
                                               allow_temp, allow_ddl, allowed_functions, err);
    if (st != MS_STATUS_OK) {
      uv_mutex_unlock(&p->lock);
      return st;
    }
  }
  uv_mutex_unlock(&p->lock);
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_pool_clear_read_policy(void *pool_h, MsErr *err) {
  MsSqlitePool *p = pool_h;
  if (p == NULL) return MS_STATUS_CLOSED;
  uv_mutex_lock(&p->lock);
  if (p->closed) {
    uv_mutex_unlock(&p->lock);
    return MS_STATUS_CLOSED;
  }
  for (size_t i = 0; i < p->reader_count; i++) {
    const uint8_t st = msstd_sqlite_clear_policy(p->readers[i], err);
    if (st != MS_STATUS_OK) {
      uv_mutex_unlock(&p->lock);
      return st;
    }
  }
  uv_mutex_unlock(&p->lock);
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_pool_close(void *pool_h, MsErr *err) {
  MsSqlitePool *p = pool_h;
  if (p == NULL) return MS_STATUS_OK;
  uv_mutex_lock(&p->lock);
  if (p->closed) {
    uv_mutex_unlock(&p->lock);
    return MS_STATUS_OK;
  }
  p->closed = true;
  wake_all_closed(&p->reader_head, &p->reader_tail);
  wake_all_closed(&p->writer_head, &p->writer_tail);
  MsSqliteDb *writer = p->writer;
  p->writer = NULL;
  MsSqliteDb **readers = p->readers;
  const size_t rcount = p->reader_count;
  p->readers = NULL;
  p->reader_count = 0;
  bool *rbusy = p->reader_busy;
  p->reader_busy = NULL;
  uv_mutex_unlock(&p->lock);

  uint8_t first_err = MS_STATUS_OK;
  for (size_t i = 0; i < rcount; i++) {
    MsErr cur = {0};
    const uint8_t st = msstd_sqlite_close(readers[i], &cur);
    if (st != MS_STATUS_OK && first_err == MS_STATUS_OK) {
      first_err = st;
      if (err != NULL)
        *err = cur;
      else
        ms_err_release(&cur);
    } else {
      ms_err_release(&cur);
    }
    ms_sqlite_db_free(readers[i]);
  }
  ms_free(readers);
  ms_free(rbusy);
  if (writer != NULL) {
    MsErr cur = {0};
    const uint8_t st = msstd_sqlite_close(writer, &cur);
    if (st != MS_STATUS_OK && first_err == MS_STATUS_OK) {
      first_err = st;
      if (err != NULL)
        *err = cur;
      else
        ms_err_release(&cur);
    } else {
      ms_err_release(&cur);
    }
    ms_sqlite_db_free(writer);
  }
  return first_err;
}

void ms_sqlite_pool_free(void *pool_h) {
  MsSqlitePool *p = pool_h;
  if (p == NULL) return;
  if (!p->closed) {
    MsErr ignored = {0};
    (void)msstd_sqlite_pool_close(p, &ignored);
    ms_err_release(&ignored);
  }
  uv_mutex_destroy(&p->lock);
  ms_free(p);
}
