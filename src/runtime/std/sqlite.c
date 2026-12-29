/* runtime/std/sqlite.c: vendored SQLite 3.55.0 database lifecycle, script execution, and shared helpers. */
#define _POSIX_C_SOURCE 200809L
#include "runtime/std/sqlite_internal.h"

#include <limits.h>

#include "base/alloc.h"
#include "base/cstr.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/task.h"
#include "runtime/io/io.h"
#include "runtime/std/fail.h"

static const char EMPTY_BUF[1] = {0};

bool ms_sqlite_has_nul(MsSpan s) {
  size_t at = 0;
  return ms_span_find(s, ms_span_of((const uint8_t *)"\0", 1), &at);
}

bool ms_sqlite_is_memory_path(MsSpan path, bool uri) {
  if (path.len == 0) return true;
  if (ms_span_equal(path, ms_span_of_text(":memory:"))) return true;
  if (uri) {
    size_t at = 0;
    if (ms_span_find(path, ms_span_of_text("mode=memory"), &at)) return true;
    if (ms_span_find(path, ms_span_of_text(":memory:"), &at)) return true;
  }
  return false;
}

uint8_t ms_sqlite_status_of(int rc, int extended) {
  const int primary = rc & 0xFF;
  if (primary == SQLITE_OK || primary == SQLITE_ROW || primary == SQLITE_DONE) return MS_STATUS_OK;
  if (extended == SQLITE_CONSTRAINT_UNIQUE || extended == SQLITE_CONSTRAINT_PRIMARYKEY) return MS_STATUS_ALREADY_EXISTS;
  switch (primary) {
    case SQLITE_BUSY:
    case SQLITE_LOCKED: return MS_STATUS_BUSY;
    case SQLITE_READONLY: return MS_STATUS_READ_ONLY;
    case SQLITE_PERM:
    case SQLITE_AUTH: return MS_STATUS_PERMISSION_DENIED;
    case SQLITE_CANTOPEN: return MS_STATUS_NOT_FOUND;
    case SQLITE_CONSTRAINT:
    case SQLITE_MISUSE: return MS_STATUS_INVALID_INPUT;
    case SQLITE_FULL: return MS_STATUS_NO_SPACE;
    case SQLITE_TOOBIG: return MS_STATUS_LIMIT_EXCEEDED;
    case SQLITE_RANGE: return MS_STATUS_OUT_OF_RANGE;
    case SQLITE_MISMATCH:
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB: return MS_STATUS_INVALID_DATA;
    case SQLITE_INTERRUPT: return ms_std_cancelled() ? MS_STATUS_CANCELLED : MS_STATUS_FAILED;
    default: return MS_STATUS_FAILED;
  }
}

uint8_t ms_sqlite_fail_msg(uint8_t status, const char *msg, MsErr *err) {
  if (err != NULL && msg != NULL && msg[0] != '\0') ms_err_set_span(err, ms_span_of_text(msg));
  return status;
}

static void append_sql_offset(MsStrBuild *sb, sqlite3 *db, MsSpan sql) {
  if (db == NULL) return;
  const int off = sqlite3_error_offset(db);
  if (off < 0) return;
  ms_strbuild_append_text(sb, " at offset ");
  ms_strbuild_append_i64(sb, off);
  if (sql.ptr != NULL && (size_t)off < sql.len) {
    ms_strbuild_append_text(sb, " near \"");
    size_t n = sql.len - (size_t)off;
    if (n > 32) n = 32;
    for (size_t i = 0; i < n; i++) {
      const uint8_t ch = sql.ptr[(size_t)off + i];
      if (ch == '\n' || ch == '\r' || ch == '\t') {
        ms_strbuild_append_byte(sb, ' ');
      } else if (ch >= 0x20 && ch != '"' && ch != '\\') {
        ms_strbuild_append_byte(sb, ch);
      } else if (ch == '"' || ch == '\\') {
        ms_strbuild_append_byte(sb, '\\');
        ms_strbuild_append_byte(sb, ch);
      }
    }
    ms_strbuild_append_byte(sb, '"');
  }
}

uint8_t ms_sqlite_fail_sql(sqlite3 *db, int rc, const char *op, MsSpan sql, MsErr *err) {
  const int ext = db != NULL ? sqlite3_extended_errcode(db) : rc;
  uint8_t st = ms_sqlite_status_of(rc, ext);
  if (st == MS_STATUS_CANCELLED) return st;
  const char *msg = db != NULL ? sqlite3_errmsg(db) : sqlite3_errstr(rc);
  if (st == MS_STATUS_FAILED && (rc & 0xFF) == SQLITE_ERROR && msg != NULL &&
      ms_span_starts_with(ms_span_of_text(msg), ms_span_of_text("not authorized")))
    st = MS_STATUS_PERMISSION_DENIED;
  if (err != NULL) {
    MsStrBuild sb = ms_strbuild_new();
    ms_strbuild_append_text(&sb, "sqlite ");
    ms_strbuild_append_text(&sb, op);
    ms_strbuild_append_text(&sb, ": ");
    ms_strbuild_append_text(&sb, msg != NULL ? msg : "unknown error");
    append_sql_offset(&sb, db, sql);
    ms_err_set(err, ms_strbuild_finish(&sb));
  }
  return st;
}

uint8_t ms_sqlite_fail_db(sqlite3 *db, int rc, const char *op, MsErr *err) {
  return ms_sqlite_fail_sql(db, rc, op, (MsSpan){0}, err);
}

static void on_sqlite_cancel(void *data) {
  MsSqliteCancelCtx *ctx = data;
  if (ctx == NULL) return;
  atomic_store_explicit(&ctx->cancelled, true, memory_order_release);
  if (ctx->db != NULL) {
    sqlite3 *raw = atomic_load_explicit(&ctx->db->raw_db, memory_order_acquire);
    if (raw != NULL) sqlite3_interrupt(raw);
  }
}

bool ms_sqlite_run(bool use_pool, void (*fn)(void *), void *job, MsErr *err, uint8_t *status_out) {
  if (ms_std_cancelled()) {
    *status_out = MS_STATUS_CANCELLED;
    return false;
  }
  if (!use_pool || ms_pool_on_thread() || ms_task_count() <= 1 || ms_task_others_stalled()) {
    fn(job);
    return true;
  }
  if (ms_pool_run_shielded(fn, job) != MS_POOL_DONE) {
    ms_err_release(err);
    *status_out = MS_STATUS_CANCELLED;
    return false;
  }
  return true;
}

bool ms_sqlite_run_cancelable(MsSqliteCancelCtx *ctx, void (*fn)(void *), void *job, MsErr *err, uint8_t *status_out) {
  if (ms_std_cancelled()) {
    *status_out = MS_STATUS_CANCELLED;
    return false;
  }
  atomic_init(&ctx->cancelled, false);
  if (ms_pool_on_thread() || ms_task_count() <= 1 || ms_task_others_stalled()) {
    fn(job);
    return true;
  }
  if (ms_pool_run_interruptible(fn, on_sqlite_cancel, job) != MS_POOL_DONE) {
    ms_err_release(err);
    *status_out = MS_STATUS_CANCELLED;
    return false;
  }
  return true;
}

void ms_sqlite_stmt_unlink_locked(MsSqliteStmt *s) {
  if (s->db == NULL) return;
  if (s->prev != NULL)
    s->prev->next = s->next;
  else
    s->db->stmts = s->next;
  if (s->next != NULL) s->next->prev = s->prev;
  s->prev = NULL;
  s->next = NULL;
  s->db = NULL;
}

void ms_sqlite_stmt_link_locked(MsSqliteDb *d, MsSqliteStmt *s) {
  s->db = d;
  s->prev = NULL;
  s->next = d->stmts;
  if (d->stmts != NULL) d->stmts->prev = s;
  d->stmts = s;
}

/* Skips leading ASCII whitespace and SQL line or block comments. */
const char *ms_sqlite_skip_trivia(const char *p, const char *end) {
  while (p < end) {
    const unsigned char c = (unsigned char)*p;
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
      p++;
    } else if (c == '-' && p + 1 < end && p[1] == '-') {
      p += 2;
      while (p < end && *p != '\n') p++;
    } else if (c == '/' && p + 1 < end && p[1] == '*') {
      p += 2;
      while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) p++;
      p = (p + 1 < end) ? p + 2 : end;
    } else {
      break;
    }
  }
  return p;
}

static int map_limit_id(int64_t id) {
  switch (id) {
    case MS_SQLITE_LIMIT_LENGTH: return SQLITE_LIMIT_LENGTH;
    case MS_SQLITE_LIMIT_SQL_LENGTH: return SQLITE_LIMIT_SQL_LENGTH;
    case MS_SQLITE_LIMIT_COLUMN: return SQLITE_LIMIT_COLUMN;
    case MS_SQLITE_LIMIT_EXPR_DEPTH: return SQLITE_LIMIT_EXPR_DEPTH;
    case MS_SQLITE_LIMIT_COMPOUND_SELECT: return SQLITE_LIMIT_COMPOUND_SELECT;
    case MS_SQLITE_LIMIT_VDBE_OP: return SQLITE_LIMIT_VDBE_OP;
    case MS_SQLITE_LIMIT_FUNCTION_ARG: return SQLITE_LIMIT_FUNCTION_ARG;
    case MS_SQLITE_LIMIT_ATTACHED: return SQLITE_LIMIT_ATTACHED;
    case MS_SQLITE_LIMIT_LIKE_PATTERN_LENGTH: return SQLITE_LIMIT_LIKE_PATTERN_LENGTH;
    case MS_SQLITE_LIMIT_VARIABLE_NUMBER: return SQLITE_LIMIT_VARIABLE_NUMBER;
    case MS_SQLITE_LIMIT_TRIGGER_DEPTH: return SQLITE_LIMIT_TRIGGER_DEPTH;
    case MS_SQLITE_LIMIT_WORKER_THREADS: return SQLITE_LIMIT_WORKER_THREADS;
    case MS_SQLITE_LIMIT_CTES: return SQLITE_LIMIT_CTES;
    default: return -1;
  }
}

/* ---- shared low-level bind & column helpers ---- */

int ms_sqlite_find_param(sqlite3_stmt *stmt, MsSpan name) {
  if (name.len == 0 || ms_sqlite_has_nul(name)) return 0;
  MsStackCStr cstr;
  const char *raw = ms_stack_cstr_init(&cstr, name);
  int idx = sqlite3_bind_parameter_index(stmt, raw);
  ms_stack_cstr_free(&cstr);
  if (idx > 0) return idx;
  if (name.ptr[0] == ':' || name.ptr[0] == '@' || name.ptr[0] == '$') return 0;
  static const char PREFIXES[3] = {':', '@', '$'};
  char stack_buf[256];
  char *buf = name.len + 2 <= sizeof stack_buf ? stack_buf : ms_alloc(name.len + 2);
  if (name.len > 0) __builtin_memcpy(buf + 1, name.ptr, name.len);
  buf[name.len + 1] = '\0';
  for (size_t i = 0; i < 3; i++) {
    buf[0] = PREFIXES[i];
    idx = sqlite3_bind_parameter_index(stmt, buf);
    if (idx > 0) break;
  }
  if (buf != stack_buf) ms_free(buf);
  return idx;
}

uint8_t ms_sqlite_bind_text_raw(sqlite3 *db, sqlite3_stmt *stmt, int index, MsSpan span, MsErr *err) {
  const char *ptr = span.len > 0 ? (const char *)span.ptr : EMPTY_BUF;
  const int rc = sqlite3_bind_text64(stmt, index, ptr, (sqlite3_uint64)span.len, SQLITE_TRANSIENT, SQLITE_UTF8);
  return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind_text", err);
}

uint8_t ms_sqlite_bind_blob_raw(sqlite3 *db, sqlite3_stmt *stmt, int index, MsSpan span, MsErr *err) {
  const void *ptr = span.len > 0 ? (const void *)span.ptr : (const void *)EMPTY_BUF;
  const int rc = sqlite3_bind_blob64(stmt, index, ptr, (sqlite3_uint64)span.len, SQLITE_TRANSIENT);
  return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind_blob", err);
}

uint8_t ms_sqlite_col_text_raw(sqlite3_stmt *stmt, int col, MsString *out, MsErr *err) {
  const unsigned char *text = sqlite3_column_text(stmt, col);
  const int len = sqlite3_column_bytes(stmt, col);
  if (len <= 0 || text == NULL) {
    *out = ms_string_empty();
    return MS_STATUS_OK;
  }
  if (!ms_utf8_is_valid(text, (size_t)len))
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite column text is not valid UTF-8", err);
  *out = ms_string_from_span(ms_span_of(text, (size_t)len));
  return MS_STATUS_OK;
}

uint8_t ms_sqlite_col_blob_raw(sqlite3_stmt *stmt, int col, MsBytes *out) {
  const void *blob = sqlite3_column_blob(stmt, col);
  const int len = sqlite3_column_bytes(stmt, col);
  if (len <= 0 || blob == NULL) {
    *out = (MsBytes){0};
    return MS_STATUS_OK;
  }
  *out = ms_bytes_from_span(ms_span_of((const uint8_t *)blob, (size_t)len));
  return MS_STATUS_OK;
}

/* ---- version ---- */

void ms_sqlite_version(MsString *out) { *out = ms_string_from_span(ms_span_of_text(sqlite3_libversion())); }

/* ---- database open / close / control ---- */

typedef struct OpenJob {
  const char *path;
  int flags;
  bool wal;
  bool foreign_keys;
  bool is_memory;
  bool readonly;
  int busy_timeout_ms;
  sqlite3 *db;
  uint8_t status;
  MsErr err;
} OpenJob;

static uint8_t run_pragma(sqlite3 *db, const char *sql, MsErr *err) {
  sqlite3_stmt *stmt = NULL;
  int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  if (rc != SQLITE_OK) return ms_sqlite_fail_db(db, rc, "open", err);
  do {
    rc = sqlite3_step(stmt);
  } while (rc == SQLITE_ROW);
  const int fin = sqlite3_finalize(stmt);
  if (rc != SQLITE_DONE) return ms_sqlite_fail_db(db, rc, "open", err);
  if (fin != SQLITE_OK) return ms_sqlite_fail_db(db, fin, "open", err);
  return MS_STATUS_OK;
}

uint8_t ms_sqlite_open_raw_sync(const char *path, int flags, bool wal, bool foreign_keys, bool is_memory, bool readonly,
                                int busy_timeout_ms, sqlite3 **db_out, MsErr *err) {
  *db_out = NULL;
  sqlite3 *db = NULL;
  const int rc = sqlite3_open_v2(path, &db, flags, NULL);
  if (rc != SQLITE_OK) {
    const uint8_t st = ms_sqlite_fail_db(db, rc, "open", err);
    if (db != NULL) (void)sqlite3_close(db);
    return st;
  }
  (void)sqlite3_extended_result_codes(db, 1);
  if (busy_timeout_ms > 0) (void)sqlite3_busy_timeout(db, busy_timeout_ms);
  if (readonly) {
    const uint8_t st = run_pragma(db, "PRAGMA query_only = ON", err);
    if (st != MS_STATUS_OK) {
      (void)sqlite3_close(db);
      return st;
    }
  }
  if (foreign_keys) {
    const uint8_t st = run_pragma(db, "PRAGMA foreign_keys = ON", err);
    if (st != MS_STATUS_OK) {
      (void)sqlite3_close(db);
      return st;
    }
  }
  if (wal && !is_memory && !readonly) {
    uint8_t st = run_pragma(db, "PRAGMA journal_mode = WAL", err);
    if (st == MS_STATUS_OK) st = run_pragma(db, "PRAGMA synchronous = NORMAL", err);
    if (st != MS_STATUS_OK) {
      (void)sqlite3_close(db);
      return st;
    }
  }
  ms_sqlite_register_vec(db);
  *db_out = db;
  return MS_STATUS_OK;
}

MsSqliteDb *ms_sqlite_wrap_db(sqlite3 *db, bool use_pool) {
  MsSqliteDb *d = ms_alloc_zeroed(sizeof *d);
  d->db = db;
  atomic_init(&d->raw_db, db);
  d->use_pool = use_pool;
  (void)uv_mutex_init(&d->lock);
  return d;
}

static void open_job_run(void *data) {
  OpenJob *j = data;
  j->status = ms_sqlite_open_raw_sync(j->path, j->flags, j->wal, j->foreign_keys, j->is_memory, j->readonly,
                                      j->busy_timeout_ms, &j->db, &j->err);
}

uint8_t msstd_sqlite_open(const MsString *path, int64_t mode, uint8_t uri, uint8_t wal, uint8_t foreign_keys,
                          int64_t busy_timeout_ms, void **out, MsErr *err) {
  *out = NULL;
  const MsSpan span = ms_string_span(path);
  if (ms_sqlite_has_nul(span)) return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite path contains NUL byte", err);
  if (busy_timeout_ms < 0 || busy_timeout_ms > INT_MAX)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite busy_timeout out of range", err);
  int flags = 0;
  switch (mode) {
    case MS_SQLITE_OPEN_READONLY: flags = SQLITE_OPEN_READONLY; break;
    case MS_SQLITE_OPEN_READWRITE: flags = SQLITE_OPEN_READWRITE; break;
    case MS_SQLITE_OPEN_READWRITE_CREATE: flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE; break;
    default: return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite invalid open mode", err);
  }
  if (uri != 0) flags |= SQLITE_OPEN_URI;
  const bool is_mem = ms_sqlite_is_memory_path(span, uri != 0);
  MsStackCStr cpath;
  OpenJob j = {
      .path = ms_stack_cstr_init(&cpath, span),
      .flags = flags,
      .wal = wal != 0,
      .foreign_keys = foreign_keys != 0,
      .is_memory = is_mem,
      .readonly = mode == MS_SQLITE_OPEN_READONLY,
      .busy_timeout_ms = (int)busy_timeout_ms,
  };
  uint8_t st = MS_STATUS_OK;
  const bool ran = ms_sqlite_run(!is_mem, open_job_run, &j, err, &st);
  ms_stack_cstr_free(&cpath);
  if (!ran) {
    ms_err_release(&j.err);
    if (j.db != NULL) (void)sqlite3_close(j.db);
    return st;
  }
  if (j.status != MS_STATUS_OK) {
    if (err != NULL)
      *err = j.err;
    else
      ms_err_release(&j.err);
    return j.status;
  }
  *out = ms_sqlite_wrap_db(j.db, !is_mem);
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_close(void *db_h, MsErr *err) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return MS_STATUS_OK;
  uv_mutex_lock(&d->lock);
  if (d->closed) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_OK;
  }
  d->closed = true;
  atomic_store_explicit(&d->raw_db, NULL, memory_order_release);
  ms_sqlite_cache_clear_locked(d);
  ms_sqlite_policy_free_locked(d);
  while (d->stmts != NULL) {
    MsSqliteStmt *s = d->stmts;
    ms_sqlite_stmt_unlink_locked(s);
    if (s->stmt != NULL) {
      (void)sqlite3_finalize(s->stmt);
      s->stmt = NULL;
    }
    s->has_row = false;
  }
  sqlite3 *raw = d->db;
  d->db = NULL;
  uv_mutex_unlock(&d->lock);
  if (raw == NULL) return MS_STATUS_OK;
  const int rc = sqlite3_close(raw);
  return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(raw, rc, "close", err);
}

void ms_sqlite_db_free(void *db_h) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return;
  if (!d->closed) {
    MsErr ignored = {0};
    (void)msstd_sqlite_close(d, &ignored);
    ms_err_release(&ignored);
  }
  uv_mutex_destroy(&d->lock);
  ms_free(d);
}

typedef struct ScriptJob {
  MsSqliteCancelCtx cancel;
  MsSpan sql;
  uint8_t status;
  MsErr err;
} ScriptJob;

static void script_job_run(void *data) {
  ScriptJob *j = data;
  MsSqliteDb *d = j->cancel.db;
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    j->status = MS_STATUS_CLOSED;
    return;
  }
  const char *p = (const char *)j->sql.ptr;
  const char *end = p + j->sql.len;
  while (p < end) {
    if (atomic_load_explicit(&j->cancel.cancelled, memory_order_acquire)) {
      uv_mutex_unlock(&d->lock);
      j->status = MS_STATUS_CANCELLED;
      return;
    }
    p = ms_sqlite_skip_trivia(p, end);
    if (p >= end) break;
    const size_t rem = (size_t)(end - p);
    const int chunk = rem > (size_t)INT_MAX ? INT_MAX : (int)rem;
    sqlite3_stmt *stmt = NULL;
    const char *tail = NULL;
    int rc = sqlite3_prepare_v2(d->db, p, chunk, &stmt, &tail);
    if (rc != SQLITE_OK) {
      j->status = ms_sqlite_fail_sql(d->db, rc, "exec_script", ms_span_of((const uint8_t *)p, rem), &j->err);
      uv_mutex_unlock(&d->lock);
      return;
    }
    if (stmt != NULL) {
      do {
        if (atomic_load_explicit(&j->cancel.cancelled, memory_order_acquire)) {
          rc = SQLITE_INTERRUPT;
          break;
        }
        rc = sqlite3_step(stmt);
      } while (rc == SQLITE_ROW);
      const int fin = sqlite3_finalize(stmt);
      if (rc != SQLITE_DONE) {
        j->status = ms_sqlite_fail_db(d->db, rc, "exec_script", &j->err);
        uv_mutex_unlock(&d->lock);
        return;
      }
      if (fin != SQLITE_OK) {
        j->status = ms_sqlite_fail_db(d->db, fin, "exec_script", &j->err);
        uv_mutex_unlock(&d->lock);
        return;
      }
    }
    if (tail == NULL || tail <= p) break;
    p = tail;
  }
  j->status = MS_STATUS_OK;
  uv_mutex_unlock(&d->lock);
}

uint8_t msstd_sqlite_exec_script(void *db_h, const MsString *sql, MsErr *err) {
  MsSqliteDb *d = db_h;
  if (d == NULL || d->closed) return MS_STATUS_CLOSED;
  const MsSpan span = ms_string_span(sql);
  if (ms_sqlite_has_nul(span)) return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite SQL contains NUL byte", err);
  ScriptJob j = {.cancel = {.db = d}, .sql = span};
  uint8_t st = MS_STATUS_OK;
  if (!ms_sqlite_run_cancelable(&j.cancel, script_job_run, &j, err, &st)) {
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

int64_t ms_sqlite_changes(void *db_h) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return 0;
  uv_mutex_lock(&d->lock);
  const int64_t n = (!d->closed && d->db != NULL) ? sqlite3_changes64(d->db) : 0;
  uv_mutex_unlock(&d->lock);
  return n;
}

int64_t ms_sqlite_total_changes(void *db_h) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return 0;
  uv_mutex_lock(&d->lock);
  const int64_t n = (!d->closed && d->db != NULL) ? sqlite3_total_changes64(d->db) : 0;
  uv_mutex_unlock(&d->lock);
  return n;
}

int64_t ms_sqlite_last_insert_rowid(void *db_h) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return 0;
  uv_mutex_lock(&d->lock);
  const int64_t id = (!d->closed && d->db != NULL) ? sqlite3_last_insert_rowid(d->db) : 0;
  uv_mutex_unlock(&d->lock);
  return id;
}

uint8_t ms_sqlite_in_transaction(void *db_h) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return 0;
  uv_mutex_lock(&d->lock);
  const uint8_t tx = (!d->closed && d->db != NULL && sqlite3_get_autocommit(d->db) == 0) ? 1 : 0;
  uv_mutex_unlock(&d->lock);
  return tx;
}

uint8_t ms_sqlite_is_readonly(void *db_h, const MsString *schema) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return 0;
  const MsSpan span = ms_string_span(schema);
  if (ms_sqlite_has_nul(span)) return 0;
  MsStackCStr cs;
  const char *name = ms_stack_cstr_init(&cs, span);
  uv_mutex_lock(&d->lock);
  const uint8_t ro = (!d->closed && d->db != NULL && sqlite3_db_readonly(d->db, name) == 1) ? 1 : 0;
  uv_mutex_unlock(&d->lock);
  ms_stack_cstr_free(&cs);
  return ro;
}

uint8_t msstd_sqlite_busy_timeout(void *db_h, int64_t ms, MsErr *err) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return MS_STATUS_CLOSED;
  if (ms < 0 || ms > INT_MAX)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite busy_timeout out of range", err);
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const int rc = sqlite3_busy_timeout(d->db, (int)ms);
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rc, "busy_timeout", err);
  uv_mutex_unlock(&d->lock);
  return st;
}

void ms_sqlite_interrupt(void *db_h) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return;
  sqlite3 *raw = atomic_load_explicit(&d->raw_db, memory_order_acquire);
  if (raw != NULL) sqlite3_interrupt(raw);
}

typedef struct CheckpointJob {
  MsSqliteCancelCtx cancel;
  const char *schema;
  int mode;
  MsSqliteCheckpoint result;
  uint8_t status;
  MsErr err;
} CheckpointJob;

static void checkpoint_job_run(void *data) {
  CheckpointJob *j = data;
  MsSqliteDb *d = j->cancel.db;
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    j->status = MS_STATUS_CLOSED;
    return;
  }
  if (atomic_load_explicit(&j->cancel.cancelled, memory_order_acquire)) {
    uv_mutex_unlock(&d->lock);
    j->status = MS_STATUS_CANCELLED;
    return;
  }
  int log_frames = 0, ckpt_frames = 0;
  const int rc = sqlite3_wal_checkpoint_v2(d->db, j->schema, j->mode, &log_frames, &ckpt_frames);
  if (rc == SQLITE_OK || rc == SQLITE_BUSY) {
    j->result.log_frames = log_frames > 0 ? log_frames : 0;
    j->result.checkpointed_frames = ckpt_frames > 0 ? ckpt_frames : 0;
    j->result.busy = rc == SQLITE_BUSY ? 1 : 0;
    j->status = MS_STATUS_OK;
  } else {
    j->status = ms_sqlite_fail_db(d->db, rc, "checkpoint", &j->err);
  }
  uv_mutex_unlock(&d->lock);
}

uint8_t msstd_sqlite_checkpoint(void *db_h, const MsString *schema, int64_t mode, MsSqliteCheckpoint *out, MsErr *err) {
  *out = (MsSqliteCheckpoint){0};
  MsSqliteDb *d = db_h;
  if (d == NULL || d->closed) return MS_STATUS_CLOSED;
  int cmode = SQLITE_CHECKPOINT_PASSIVE;
  switch (mode) {
    case MS_SQLITE_CKPT_PASSIVE: cmode = SQLITE_CHECKPOINT_PASSIVE; break;
    case MS_SQLITE_CKPT_FULL: cmode = SQLITE_CHECKPOINT_FULL; break;
    case MS_SQLITE_CKPT_RESTART: cmode = SQLITE_CHECKPOINT_RESTART; break;
    case MS_SQLITE_CKPT_TRUNCATE: cmode = SQLITE_CHECKPOINT_TRUNCATE; break;
    default: return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite invalid checkpoint mode", err);
  }
  const MsSpan span = ms_string_span(schema);
  if (ms_sqlite_has_nul(span))
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite schema name contains NUL byte", err);
  MsStackCStr cs;
  CheckpointJob j = {.cancel = {.db = d}, .schema = span.len > 0 ? ms_stack_cstr_init(&cs, span) : NULL, .mode = cmode};
  uint8_t st = MS_STATUS_OK;
  const bool ran = ms_sqlite_run_cancelable(&j.cancel, checkpoint_job_run, &j, err, &st);
  if (span.len > 0) ms_stack_cstr_free(&cs);
  if (!ran) {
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
  *out = j.result;
  return MS_STATUS_OK;
}

typedef struct BackupJob {
  MsSqliteCancelCtx cancel;
  const char *dest_path;
  const char *src_schema;
  const char *dst_schema;
  int pages_per_step;
  unsigned sleep_ms;
  uint8_t status;
  MsErr err;
} BackupJob;

static void backup_job_run(void *data) {
  BackupJob *j = data;
  MsSqliteDb *d = j->cancel.db;
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    j->status = MS_STATUS_CLOSED;
    return;
  }
  sqlite3 *dest = NULL;
  int rc = sqlite3_open_v2(j->dest_path, &dest, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
  if (rc != SQLITE_OK) {
    j->status = ms_sqlite_fail_db(dest, rc, "backup", &j->err);
    if (dest != NULL) (void)sqlite3_close(dest);
    uv_mutex_unlock(&d->lock);
    return;
  }
  sqlite3_backup *bk = sqlite3_backup_init(dest, j->dst_schema, d->db, j->src_schema);
  if (bk == NULL) {
    j->status = ms_sqlite_fail_db(dest, sqlite3_errcode(dest), "backup", &j->err);
    (void)sqlite3_close(dest);
    uv_mutex_unlock(&d->lock);
    return;
  }
  do {
    if (atomic_load_explicit(&j->cancel.cancelled, memory_order_acquire)) {
      rc = SQLITE_INTERRUPT;
      break;
    }
    rc = sqlite3_backup_step(bk, j->pages_per_step);
    if ((rc == SQLITE_OK || rc == SQLITE_BUSY || rc == SQLITE_LOCKED) && j->sleep_ms > 0) uv_sleep(j->sleep_ms);
  } while (rc == SQLITE_OK || rc == SQLITE_BUSY || rc == SQLITE_LOCKED);
  const int fin = sqlite3_backup_finish(bk);
  if (rc == SQLITE_INTERRUPT && atomic_load_explicit(&j->cancel.cancelled, memory_order_acquire))
    j->status = MS_STATUS_CANCELLED;
  else if (rc != SQLITE_DONE)
    j->status = ms_sqlite_fail_db(dest, rc, "backup", &j->err);
  else if (fin != SQLITE_OK)
    j->status = ms_sqlite_fail_db(dest, fin, "backup", &j->err);
  else
    j->status = MS_STATUS_OK;
  (void)sqlite3_close(dest);
  uv_mutex_unlock(&d->lock);
}

uint8_t msstd_sqlite_backup(void *db_h, const MsString *dest_path, const MsString *src_schema,
                            const MsString *dst_schema, int64_t pages_per_step, int64_t sleep_ms, MsErr *err) {
  MsSqliteDb *d = db_h;
  if (d == NULL || d->closed) return MS_STATUS_CLOSED;
  const MsSpan dp = ms_string_span(dest_path);
  const MsSpan ss = ms_string_span(src_schema);
  const MsSpan ds = ms_string_span(dst_schema);
  if (dp.len == 0 || ms_sqlite_has_nul(dp) || ms_sqlite_has_nul(ss) || ms_sqlite_has_nul(ds))
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite backup path or schema is invalid", err);
  if (pages_per_step > INT_MAX || sleep_ms < 0 || sleep_ms > INT_MAX)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite backup options out of range", err);
  MsStackCStr cdp, css, cds;
  BackupJob j = {
      .cancel = {.db = d},
      .dest_path = ms_stack_cstr_init(&cdp, dp),
      .src_schema = ss.len > 0 ? ms_stack_cstr_init(&css, ss) : "main",
      .dst_schema = ds.len > 0 ? ms_stack_cstr_init(&cds, ds) : "main",
      .pages_per_step = pages_per_step <= 0 ? -1 : (int)pages_per_step,
      .sleep_ms = (unsigned)sleep_ms,
  };
  uint8_t st = MS_STATUS_OK;
  const bool ran = ms_sqlite_run_cancelable(&j.cancel, backup_job_run, &j, err, &st);
  ms_stack_cstr_free(&cdp);
  if (ss.len > 0) ms_stack_cstr_free(&css);
  if (ds.len > 0) ms_stack_cstr_free(&cds);
  if (!ran) {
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

uint8_t msstd_sqlite_limit(void *db_h, int64_t id, int64_t value, int64_t *out, MsErr *err) {
  *out = 0;
  MsSqliteDb *d = db_h;
  if (d == NULL) return MS_STATUS_CLOSED;
  const int cid = map_limit_id(id);
  if (cid < 0) return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite unknown limit", err);
  if (value < -1 || value > INT_MAX)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite limit value out of range", err);
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const int prev = sqlite3_limit(d->db, cid, (int)value);
  uv_mutex_unlock(&d->lock);
  if (prev < 0) return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite limit rejected", err);
  *out = prev;
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_snapshot(void *db_h, const MsString *schema, MsBytes *out, MsErr *err) {
  *out = (MsBytes){0};
  MsSqliteDb *d = db_h;
  if (d == NULL) return MS_STATUS_CLOSED;
  const MsSpan span = ms_string_span(schema);
  if (ms_sqlite_has_nul(span))
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite schema name contains NUL byte", err);
  MsStackCStr cs;
  const char *name = span.len > 0 ? ms_stack_cstr_init(&cs, span) : "main";
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    if (span.len > 0) ms_stack_cstr_free(&cs);
    return MS_STATUS_CLOSED;
  }
  sqlite3_int64 sz = 0;
  unsigned char *raw = sqlite3_serialize(d->db, name, &sz, 0);
  if (raw == NULL) {
    const int rc = sqlite3_errcode(d->db);
    if (rc == SQLITE_OK && sqlite3_db_filename(d->db, name) != NULL) {
      uv_mutex_unlock(&d->lock);
      if (span.len > 0) ms_stack_cstr_free(&cs);
      return MS_STATUS_OK;
    }
    const uint8_t st = rc != SQLITE_OK
                           ? ms_sqlite_fail_db(d->db, rc, "snapshot", err)
                           : ms_sqlite_fail_msg(MS_STATUS_NOT_FOUND, "sqlite snapshot: unknown schema", err);
    uv_mutex_unlock(&d->lock);
    if (span.len > 0) ms_stack_cstr_free(&cs);
    return st;
  }
  uv_mutex_unlock(&d->lock);
  if (span.len > 0) ms_stack_cstr_free(&cs);
  *out = sz > 0 ? ms_bytes_from_span(ms_span_of(raw, (size_t)sz)) : (MsBytes){0};
  sqlite3_free(raw);
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_open_snapshot(const MsBytes *data, int64_t mode, uint8_t foreign_keys, int64_t busy_timeout_ms,
                                   void **out, MsErr *err) {
  *out = NULL;
  if (busy_timeout_ms < 0 || busy_timeout_ms > INT_MAX)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite busy_timeout out of range", err);
  if (mode != MS_SQLITE_OPEN_READONLY && mode != MS_SQLITE_OPEN_READWRITE && mode != MS_SQLITE_OPEN_READWRITE_CREATE)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite invalid open mode", err);
  const MsSpan span = ms_bytes_span(data);
  sqlite3 *db = NULL;
  int rc = sqlite3_open_v2(":memory:", &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
  if (rc != SQLITE_OK) {
    const uint8_t st = ms_sqlite_fail_db(db, rc, "open_snapshot", err);
    if (db != NULL) (void)sqlite3_close(db);
    return st;
  }
  (void)sqlite3_extended_result_codes(db, 1);
  if (span.len > 0) {
    unsigned char *buf = sqlite3_malloc64((sqlite3_uint64)span.len);
    if (buf == NULL) {
      (void)sqlite3_close(db);
      return ms_sqlite_fail_msg(MS_STATUS_FAILED, "sqlite open_snapshot: out of memory", err);
    }
    __builtin_memcpy(buf, span.ptr, span.len);
    const unsigned flags =
        SQLITE_DESERIALIZE_FREEONCLOSE |
        (mode == MS_SQLITE_OPEN_READONLY ? SQLITE_DESERIALIZE_READONLY : SQLITE_DESERIALIZE_RESIZEABLE);
    rc = sqlite3_deserialize(db, "main", buf, (sqlite3_int64)span.len, (sqlite3_int64)span.len, flags);
    if (rc != SQLITE_OK) {
      const uint8_t st = ms_sqlite_fail_db(db, rc, "open_snapshot", err);
      (void)sqlite3_close(db);
      return st;
    }
    /* Verify the serialized image parses as a valid SQLite database right away. */
    rc = sqlite3_exec(db, "PRAGMA schema_version", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
      const uint8_t st = ms_sqlite_fail_db(db, rc, "open_snapshot", err);
      (void)sqlite3_close(db);
      return st;
    }
  } else if (mode == MS_SQLITE_OPEN_READONLY) {
    const uint8_t st = run_pragma(db, "PRAGMA query_only = ON", err);
    if (st != MS_STATUS_OK) {
      (void)sqlite3_close(db);
      return st;
    }
  }
  if (busy_timeout_ms > 0) (void)sqlite3_busy_timeout(db, (int)busy_timeout_ms);
  if (foreign_keys != 0) {
    const uint8_t st = run_pragma(db, "PRAGMA foreign_keys = ON", err);
    if (st != MS_STATUS_OK) {
      (void)sqlite3_close(db);
      return st;
    }
  }
  ms_sqlite_register_vec(db);
  *out = ms_sqlite_wrap_db(db, false);
  return MS_STATUS_OK;
}
