/* runtime/std/sqlite_stmt.c: SQLite prepared statement lifecycle, stepping, binding, and column accessors. */
#define _POSIX_C_SOURCE 200809L
#include "runtime/std/sqlite_internal.h"

#include <limits.h>

#include "base/alloc.h"

static const char STMT_EMPTY_BUF[1] = {0};

static int map_col_type(int t) {
  switch (t) {
    case SQLITE_INTEGER: return MS_SQLITE_TYPE_INTEGER;
    case SQLITE_FLOAT: return MS_SQLITE_TYPE_FLOAT;
    case SQLITE_TEXT: return MS_SQLITE_TYPE_TEXT;
    case SQLITE_BLOB: return MS_SQLITE_TYPE_BLOB;
    default: return MS_SQLITE_TYPE_NULL;
  }
}

static void cache_unlink_locked(MsSqliteDb *d, MsSqliteCachedStmt *n) {
  if (n->prev != NULL)
    n->prev->next = n->next;
  else
    d->cache_head = n->next;
  if (n->next != NULL)
    n->next->prev = n->prev;
  else
    d->cache_tail = n->prev;
  n->prev = NULL;
  n->next = NULL;
  d->cache_count--;
}

void ms_sqlite_cache_clear_locked(MsSqliteDb *d) {
  while (d->cache_head != NULL) {
    MsSqliteCachedStmt *n = d->cache_head;
    cache_unlink_locked(d, n);
    if (n->stmt != NULL) (void)sqlite3_finalize(n->stmt);
    ms_free(n->sql);
    ms_free(n);
  }
}

static bool cache_take_locked(MsSqliteDb *d, MsSpan sql, sqlite3_stmt **stmt_out, char **key_out, size_t *len_out) {
  for (MsSqliteCachedStmt *n = d->cache_head; n != NULL; n = n->next) {
    if (n->sql_len == sql.len && (sql.len == 0 || __builtin_memcmp(n->sql, sql.ptr, sql.len) == 0)) {
      cache_unlink_locked(d, n);
      *stmt_out = n->stmt;
      *key_out = n->sql;
      *len_out = n->sql_len;
      ms_free(n);
      return true;
    }
  }
  return false;
}

static void cache_put_locked(MsSqliteDb *d, sqlite3_stmt *stmt, char *sql, size_t sql_len) {
  if (d->closed || d->db == NULL || stmt == NULL || sql == NULL) {
    if (stmt != NULL) (void)sqlite3_finalize(stmt);
    ms_free(sql);
    return;
  }
  while (d->cache_count >= MS_SQLITE_STMT_CACHE_MAX && d->cache_tail != NULL) {
    MsSqliteCachedStmt *old = d->cache_tail;
    cache_unlink_locked(d, old);
    if (old->stmt != NULL) (void)sqlite3_finalize(old->stmt);
    ms_free(old->sql);
    ms_free(old);
  }
  MsSqliteCachedStmt *n = ms_alloc_zeroed(sizeof *n);
  n->stmt = stmt;
  n->sql = sql;
  n->sql_len = sql_len;
  n->next = d->cache_head;
  if (d->cache_head != NULL)
    d->cache_head->prev = n;
  else
    d->cache_tail = n;
  d->cache_head = n;
  d->cache_count++;
}

static uint8_t prepare_impl(void *db_h, const MsString *sql, bool cached, void **out, MsErr *err) {
  *out = NULL;
  MsSqliteDb *d = db_h;
  if (d == NULL) return MS_STATUS_CLOSED;
  const MsSpan span = ms_string_span(sql);
  if (ms_sqlite_has_nul(span)) return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite SQL contains NUL byte", err);
  if (span.len > (size_t)INT_MAX)
    return ms_sqlite_fail_msg(MS_STATUS_LIMIT_EXCEEDED, "sqlite SQL exceeds maximum length", err);
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  sqlite3_stmt *raw = NULL;
  char *key_sql = NULL;
  size_t key_len = 0;
  if (cached && cache_take_locked(d, span, &raw, &key_sql, &key_len)) {
    MsSqliteStmt *s = ms_alloc_zeroed(sizeof *s);
    s->stmt = raw;
    s->cache_sql = key_sql;
    s->cache_sql_len = key_len;
    s->cached = true;
    ms_sqlite_stmt_link_locked(d, s);
    uv_mutex_unlock(&d->lock);
    *out = s;
    return MS_STATUS_OK;
  }
  const char *p = (const char *)span.ptr;
  const char *end = p + span.len;
  const char *tail = NULL;
  const unsigned prep_flags = cached ? SQLITE_PREPARE_PERSISTENT : 0u;
  const int rc = sqlite3_prepare_v3(d->db, p != NULL ? p : STMT_EMPTY_BUF, (int)span.len, prep_flags, &raw, &tail);
  if (rc != SQLITE_OK) {
    const uint8_t st = ms_sqlite_fail_sql(d->db, rc, "prepare", span, err);
    uv_mutex_unlock(&d->lock);
    return st;
  }
  if (raw == NULL) {
    uv_mutex_unlock(&d->lock);
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite prepare: empty SQL statement", err);
  }
  if (tail != NULL && ms_sqlite_skip_trivia(tail, end) < end) {
    (void)sqlite3_finalize(raw);
    uv_mutex_unlock(&d->lock);
    return ms_sqlite_fail_msg(
        MS_STATUS_INVALID_INPUT,
        "sqlite prepare: expected a single SQL statement; use exec_script for multiple statements", err);
  }
  MsSqliteStmt *s = ms_alloc_zeroed(sizeof *s);
  s->stmt = raw;
  if (cached) {
    s->cached = true;
    s->cache_sql = ms_alloc(span.len > 0 ? span.len : 1);
    if (span.len > 0) __builtin_memcpy(s->cache_sql, span.ptr, span.len);
    s->cache_sql_len = span.len;
  }
  ms_sqlite_stmt_link_locked(d, s);
  uv_mutex_unlock(&d->lock);
  *out = s;
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_prepare(void *db_h, const MsString *sql, void **out, MsErr *err) {
  return prepare_impl(db_h, sql, false, out, err);
}

uint8_t msstd_sqlite_prepare_cached(void *db_h, const MsString *sql, void **out, MsErr *err) {
  return prepare_impl(db_h, sql, true, out, err);
}

uint8_t msstd_sqlite_stmt_close(void *stmt_h, MsErr *err) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL) return MS_STATUS_OK;
  MsSqliteDb *d = s->db;
  if (d == NULL) {
    s->stmt = NULL;
    s->has_row = false;
    ms_free(s->cache_sql);
    s->cache_sql = NULL;
    s->cache_sql_len = 0;
    return MS_STATUS_OK;
  }
  uv_mutex_lock(&d->lock);
  ms_sqlite_stmt_unlink_locked(s);
  sqlite3_stmt *raw = s->stmt;
  char *cache_sql = s->cache_sql;
  const size_t cache_len = s->cache_sql_len;
  const bool want_cache = s->cached;
  s->stmt = NULL;
  s->cache_sql = NULL;
  s->cache_sql_len = 0;
  s->has_row = false;
  sqlite3 *db = d->db;
  if (want_cache && raw != NULL && !d->closed && db != NULL) {
    const int rrc = sqlite3_reset(raw);
    const int crc = rrc == SQLITE_OK ? sqlite3_clear_bindings(raw) : rrc;
    if (crc == SQLITE_OK && !sqlite3_stmt_busy(raw)) {
      cache_put_locked(d, raw, cache_sql, cache_len);
      uv_mutex_unlock(&d->lock);
      return MS_STATUS_OK;
    }
  }
  ms_free(cache_sql);
  const int rc = raw != NULL ? sqlite3_finalize(raw) : SQLITE_OK;
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "stmt_close", err);
  uv_mutex_unlock(&d->lock);
  return st;
}

void ms_sqlite_stmt_free(void *stmt_h) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL) return;
  if (s->stmt != NULL || s->cache_sql != NULL) {
    MsErr ignored = {0};
    (void)msstd_sqlite_stmt_close(s, &ignored);
    ms_err_release(&ignored);
  }
  ms_free(s);
}

typedef struct StepJob {
  MsSqliteCancelCtx cancel;
  MsSqliteStmt *s;
  bool exec_all;
  uint8_t has_row;
  uint8_t status;
  MsErr err;
} StepJob;

static void step_job_run(void *data) {
  StepJob *j = data;
  MsSqliteStmt *s = j->s;
  MsSqliteDb *d = s->db;
  if (d == NULL) {
    j->status = MS_STATUS_CLOSED;
    return;
  }
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    j->status = MS_STATUS_CLOSED;
    return;
  }
  if (atomic_load_explicit(&j->cancel.cancelled, memory_order_acquire)) {
    uv_mutex_unlock(&d->lock);
    j->status = MS_STATUS_CANCELLED;
    return;
  }
  if (j->exec_all) {
    int rc = SQLITE_OK;
    do {
      if (atomic_load_explicit(&j->cancel.cancelled, memory_order_acquire)) {
        rc = SQLITE_INTERRUPT;
        break;
      }
      rc = sqlite3_step(s->stmt);
    } while (rc == SQLITE_ROW);
    s->has_row = false;
    if (rc != SQLITE_DONE) {
      j->status = ms_sqlite_fail_db(d->db, rc, "execute", &j->err);
      (void)sqlite3_reset(s->stmt);
    } else {
      const int rrc = sqlite3_reset(s->stmt);
      j->status = rrc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rrc, "reset", &j->err);
    }
    uv_mutex_unlock(&d->lock);
    return;
  }
  const int rc = sqlite3_step(s->stmt);
  if (rc == SQLITE_ROW) {
    s->has_row = true;
    j->has_row = 1;
    j->status = MS_STATUS_OK;
  } else if (rc == SQLITE_DONE) {
    s->has_row = false;
    j->has_row = 0;
    j->status = MS_STATUS_OK;
  } else {
    s->has_row = false;
    j->status = ms_sqlite_fail_db(d->db, rc, "step", &j->err);
    (void)sqlite3_reset(s->stmt);
  }
  uv_mutex_unlock(&d->lock);
}

uint8_t msstd_sqlite_stmt_step(void *stmt_h, uint8_t *has_row_out, MsErr *err) {
  *has_row_out = 0;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->stmt == NULL || s->db == NULL || s->db->closed) return MS_STATUS_CLOSED;
  StepJob j = {.cancel = {.db = s->db}, .s = s, .exec_all = false};
  uint8_t st = MS_STATUS_OK;
  if (!ms_sqlite_run_cancelable(&j.cancel, step_job_run, &j, err, &st)) {
    ms_err_release(&j.err);
    return st;
  }
  if (j.status != MS_STATUS_OK) {
    if (err != NULL)
      *err = j.err;
    else
      ms_err_release(&j.err);
    return j.status;
  }
  *has_row_out = j.has_row;
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_stmt_exec(void *stmt_h, MsErr *err) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->stmt == NULL || s->db == NULL || s->db->closed) return MS_STATUS_CLOSED;
  StepJob j = {.cancel = {.db = s->db}, .s = s, .exec_all = true};
  uint8_t st = MS_STATUS_OK;
  if (!ms_sqlite_run_cancelable(&j.cancel, step_job_run, &j, err, &st)) {
    ms_err_release(&j.err);
    return st;
  }
  if (j.status != MS_STATUS_OK) {
    if (err != NULL)
      *err = j.err;
    else
      ms_err_release(&j.err);
  }
  return j.status;
}

uint8_t msstd_sqlite_stmt_reset(void *stmt_h, MsErr *err) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  s->has_row = false;
  const int rc = sqlite3_reset(s->stmt);
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rc, "reset", err);
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_stmt_clear_bindings(void *stmt_h, MsErr *err) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const int rc = sqlite3_clear_bindings(s->stmt);
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rc, "clear_bindings", err);
  uv_mutex_unlock(&d->lock);
  return st;
}

/* ---- direct parameter binding & metadata ---- */

static bool check_bind_index(int64_t index, int *out, MsErr *err) {
  if (index < 1 || index > INT_MAX) {
    (void)ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite parameter index must be >= 1", err);
    return false;
  }
  *out = (int)index;
  return true;
}

uint8_t msstd_sqlite_bind_null(void *stmt_h, int64_t index, MsErr *err) {
  int idx = 0;
  if (!check_bind_index(index, &idx, err)) return MS_STATUS_OUT_OF_RANGE;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const int rc = sqlite3_bind_null(s->stmt, idx);
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rc, "bind_null", err);
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_bind_int(void *stmt_h, int64_t index, int64_t value, MsErr *err) {
  int idx = 0;
  if (!check_bind_index(index, &idx, err)) return MS_STATUS_OUT_OF_RANGE;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const int rc = sqlite3_bind_int64(s->stmt, idx, value);
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rc, "bind_int", err);
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_bind_float(void *stmt_h, int64_t index, double value, MsErr *err) {
  int idx = 0;
  if (!check_bind_index(index, &idx, err)) return MS_STATUS_OUT_OF_RANGE;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const int rc = sqlite3_bind_double(s->stmt, idx, value);
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rc, "bind_float", err);
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_bind_text(void *stmt_h, int64_t index, const MsString *value, MsErr *err) {
  int idx = 0;
  if (!check_bind_index(index, &idx, err)) return MS_STATUS_OUT_OF_RANGE;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const uint8_t st = ms_sqlite_bind_text_raw(d->db, s->stmt, idx, ms_string_span(value), err);
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_bind_blob(void *stmt_h, int64_t index, const MsBytes *value, MsErr *err) {
  int idx = 0;
  if (!check_bind_index(index, &idx, err)) return MS_STATUS_OUT_OF_RANGE;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const uint8_t st = ms_sqlite_bind_blob_raw(d->db, s->stmt, idx, ms_bytes_span(value), err);
  uv_mutex_unlock(&d->lock);
  return st;
}

int64_t ms_sqlite_bind_count(void *stmt_h) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return 0;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  const int64_t n = (s->stmt != NULL && !d->closed) ? sqlite3_bind_parameter_count(s->stmt) : 0;
  uv_mutex_unlock(&d->lock);
  return n;
}

int64_t ms_sqlite_bind_index(void *stmt_h, const MsString *name) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return 0;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  const int64_t idx = (s->stmt != NULL && !d->closed) ? ms_sqlite_find_param(s->stmt, ms_string_span(name)) : 0;
  uv_mutex_unlock(&d->lock);
  return idx;
}

uint8_t ms_sqlite_bind_name(void *stmt_h, int64_t index, MsString *out) {
  *out = ms_string_empty();
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL || index < 1 || index > INT_MAX) return 0;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  const char *name = (s->stmt != NULL && !d->closed) ? sqlite3_bind_parameter_name(s->stmt, (int)index) : NULL;
  if (name != NULL) *out = ms_string_from_span(ms_span_of_text(name));
  uv_mutex_unlock(&d->lock);
  return name != NULL ? 1 : 0;
}

/* ---- column accessors & statement introspection ---- */

static uint8_t check_col(MsSqliteStmt *s, int64_t index, bool need_row, int *col_out, MsErr *err) {
  if (s->stmt == NULL || s->db == NULL || s->db->closed) return MS_STATUS_CLOSED;
  if (need_row && !s->has_row)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite statement has no active row; call step() first", err);
  const int count = sqlite3_column_count(s->stmt);
  if (index < 0 || index >= count)
    return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite column index out of range", err);
  *col_out = (int)index;
  return MS_STATUS_OK;
}

int64_t ms_sqlite_col_count(void *stmt_h) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return 0;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  const int64_t n = (s->stmt != NULL && !d->closed) ? sqlite3_column_count(s->stmt) : 0;
  uv_mutex_unlock(&d->lock);
  return n;
}

uint8_t msstd_sqlite_col_name(void *stmt_h, int64_t index, MsString *out, MsErr *err) {
  *out = ms_string_empty();
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  int col = 0;
  const uint8_t st = check_col(s, index, false, &col, err);
  if (st == MS_STATUS_OK) {
    const char *name = sqlite3_column_name(s->stmt, col);
    *out = name != NULL ? ms_string_from_span(ms_span_of_text(name)) : ms_string_empty();
  }
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_col_type(void *stmt_h, int64_t index, int64_t *out, MsErr *err) {
  *out = MS_SQLITE_TYPE_NULL;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  int col = 0;
  const uint8_t st = check_col(s, index, true, &col, err);
  if (st == MS_STATUS_OK) *out = map_col_type(sqlite3_column_type(s->stmt, col));
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_col_int(void *stmt_h, int64_t index, int64_t *out, MsErr *err) {
  *out = 0;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  int col = 0;
  uint8_t st = check_col(s, index, true, &col, err);
  if (st == MS_STATUS_OK) {
    if (sqlite3_column_type(s->stmt, col) != SQLITE_INTEGER)
      st = ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite column is not an integer", err);
    else
      *out = sqlite3_column_int64(s->stmt, col);
  }
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_col_float(void *stmt_h, int64_t index, double *out, MsErr *err) {
  *out = 0.0;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  int col = 0;
  uint8_t st = check_col(s, index, true, &col, err);
  if (st == MS_STATUS_OK) {
    const int t = sqlite3_column_type(s->stmt, col);
    if (t != SQLITE_FLOAT && t != SQLITE_INTEGER)
      st = ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite column is not a number", err);
    else
      *out = sqlite3_column_double(s->stmt, col);
  }
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_col_text(void *stmt_h, int64_t index, MsString *out, MsErr *err) {
  *out = ms_string_empty();
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  int col = 0;
  uint8_t st = check_col(s, index, true, &col, err);
  if (st == MS_STATUS_OK) {
    if (sqlite3_column_type(s->stmt, col) != SQLITE_TEXT)
      st = ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite column is not text", err);
    else
      st = ms_sqlite_col_text_raw(s->stmt, col, out, err);
  }
  uv_mutex_unlock(&d->lock);
  return st;
}

uint8_t msstd_sqlite_col_blob(void *stmt_h, int64_t index, MsBytes *out, MsErr *err) {
  *out = (MsBytes){0};
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  int col = 0;
  uint8_t st = check_col(s, index, true, &col, err);
  if (st == MS_STATUS_OK) {
    if (sqlite3_column_type(s->stmt, col) != SQLITE_BLOB)
      st = ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite column is not a blob", err);
    else
      st = ms_sqlite_col_blob_raw(s->stmt, col, out);
  }
  uv_mutex_unlock(&d->lock);
  return st;
}

void ms_sqlite_stmt_sql(void *stmt_h, MsString *out) {
  *out = ms_string_empty();
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  const char *sql = (s->stmt != NULL && !d->closed) ? sqlite3_sql(s->stmt) : NULL;
  if (sql != NULL) *out = ms_string_from_span(ms_span_of_text(sql));
  uv_mutex_unlock(&d->lock);
}

uint8_t ms_sqlite_stmt_expanded_sql(void *stmt_h, MsString *out) {
  *out = ms_string_empty();
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return 0;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  char *sql = (s->stmt != NULL && !d->closed) ? sqlite3_expanded_sql(s->stmt) : NULL;
  if (sql != NULL) {
    *out = ms_string_from_span(ms_span_of_text(sql));
    sqlite3_free(sql);
  }
  uv_mutex_unlock(&d->lock);
  return sql != NULL ? 1 : 0;
}

uint8_t ms_sqlite_stmt_readonly(void *stmt_h) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return 0;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  const uint8_t ro = (s->stmt != NULL && !d->closed && sqlite3_stmt_readonly(s->stmt) != 0) ? 1 : 0;
  uv_mutex_unlock(&d->lock);
  return ro;
}
