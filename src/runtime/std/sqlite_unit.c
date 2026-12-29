/* runtime/std/sqlite_unit.c: unit tests for vendored SQLite 3 runtime primitives. */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define UNIT_PID() ((long)_getpid())
#else
#include <unistd.h>
#define UNIT_PID() ((long)getpid())
#endif

#include "abi/abi.h"
#include "abi/err_text.h"
#include "abi/status.h"
#include "base/bytes.h"
#include "base/cstr.h"
#include "base/list.h"
#include "base/string.h"
#include "runtime/std/sqlite_internal.h"

void ms_sqlite_version(MsString *out);
uint8_t msstd_sqlite_open(const MsString *path, int64_t mode, uint8_t uri, uint8_t wal, uint8_t foreign_keys,
                          int64_t busy_timeout_ms, void **out, MsErr *err);
uint8_t msstd_sqlite_close(void *db_h, MsErr *err);
void ms_sqlite_db_free(void *db_h);
uint8_t msstd_sqlite_exec_script(void *db_h, const MsString *sql, MsErr *err);
uint8_t msstd_sqlite_prepare(void *db_h, const MsString *sql, void **out, MsErr *err);
uint8_t msstd_sqlite_stmt_close(void *stmt_h, MsErr *err);
void ms_sqlite_stmt_free(void *stmt_h);
uint8_t msstd_sqlite_stmt_step(void *stmt_h, uint8_t *has_row_out, MsErr *err);
uint8_t msstd_sqlite_stmt_exec(void *stmt_h, MsErr *err);
int64_t ms_sqlite_changes(void *db_h);
uint8_t msstd_sqlite_bind_text(void *stmt_h, int64_t index, const MsString *value, MsErr *err);
uint8_t msstd_sqlite_bind_blob(void *stmt_h, int64_t index, const MsBytes *value, MsErr *err);
uint8_t msstd_sqlite_col_type(void *stmt_h, int64_t index, int64_t *out, MsErr *err);
uint8_t msstd_sqlite_col_int(void *stmt_h, int64_t index, int64_t *out, MsErr *err);
uint8_t msstd_sqlite_col_float(void *stmt_h, int64_t index, double *out, MsErr *err);
uint8_t msstd_sqlite_col_text(void *stmt_h, int64_t index, MsString *out, MsErr *err);
uint8_t msstd_sqlite_col_blob(void *stmt_h, int64_t index, MsBytes *out, MsErr *err);
uint8_t msstd_sqlite_limit(void *db_h, int64_t id, int64_t value, int64_t *out, MsErr *err);
uint8_t msstd_sqlite_prepare_cached(void *db_h, const MsString *sql, void **out, MsErr *err);
uint8_t msstd_sqlite_snapshot(void *db_h, const MsString *schema, MsBytes *out, MsErr *err);
uint8_t msstd_sqlite_open_snapshot(const MsBytes *data, int64_t mode, uint8_t foreign_keys, int64_t busy_timeout_ms,
                                   void **out, MsErr *err);
uint8_t msstd_sqlite_pool_open(const MsString *path, int64_t max_readers, uint8_t uri, uint8_t wal,
                               uint8_t foreign_keys, int64_t busy_timeout_ms, void **out, MsErr *err);
uint8_t msstd_sqlite_pool_acquire_reader(void *pool_h, void **db_out, MsErr *err);
void ms_sqlite_pool_release_reader(void *pool_h, void *db_h);
uint8_t msstd_sqlite_pool_acquire_writer(void *pool_h, void **db_out, MsErr *err);
void ms_sqlite_pool_release_writer(void *pool_h, void *db_h);
uint8_t msstd_sqlite_pool_set_read_policy(void *pool_h, uint8_t read_only, const MsList *allowed_tables,
                                          uint8_t allow_pragma, uint8_t allow_attach, uint8_t allow_temp,
                                          uint8_t allow_ddl, const MsList *allowed_functions, MsErr *err);
uint8_t msstd_sqlite_pool_clear_read_policy(void *pool_h, MsErr *err);
uint8_t msstd_sqlite_pool_close(void *pool_h, MsErr *err);
void ms_sqlite_pool_free(void *pool_h);

#define CHECK(cond)                                                                          \
  do {                                                                                       \
    if (!(cond)) {                                                                           \
      (void)fprintf(stderr, "sqlite_unit failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      exit(1);                                                                               \
    }                                                                                        \
  } while (0)

static MsString str(const char *s) { return ms_string_from_span(ms_span_of_text(s)); }

static MsBytes pack_f32_le(const float *vals, size_t n) {
  uint8_t buf[32];
  CHECK(n * 4 <= sizeof buf);
  for (size_t i = 0; i < n; i++) {
    uint32_t bits = 0;
    memcpy(&bits, &vals[i], 4);
    buf[i * 4 + 0] = (uint8_t)(bits & 0xffU);
    buf[i * 4 + 1] = (uint8_t)((bits >> 8U) & 0xffU);
    buf[i * 4 + 2] = (uint8_t)((bits >> 16U) & 0xffU);
    buf[i * 4 + 3] = (uint8_t)((bits >> 24U) & 0xffU);
  }
  return ms_bytes_from_span(ms_span_of(buf, n * 4));
}

static void test_version_and_empty_binds(void) {
  MsString ver = ms_string_empty();
  ms_sqlite_version(&ver);
  CHECK(ms_span_starts_with(ms_string_span(&ver), ms_span_of_text("3.55")));
  ms_string_release(&ver);

  void *db = NULL;
  MsErr err = {0};
  MsString mem = str(":memory:");
  CHECK(msstd_sqlite_open(&mem, MS_SQLITE_OPEN_READWRITE_CREATE, 0, 1, 1, 5000, &db, &err) == MS_STATUS_OK);
  ms_string_release(&mem);
  ms_err_release(&err);

  MsString ddl = str("CREATE TABLE t (s TEXT, b BLOB);");
  CHECK(msstd_sqlite_exec_script(db, &ddl, &err) == MS_STATUS_OK);
  ms_string_release(&ddl);

  void *ins = NULL;
  MsString isql = str("INSERT INTO t (s, b) VALUES (?, ?)");
  CHECK(msstd_sqlite_prepare(db, &isql, &ins, &err) == MS_STATUS_OK);
  ms_string_release(&isql);

  MsString empty_s = ms_string_empty();
  MsBytes empty_b = {0};
  CHECK(msstd_sqlite_bind_text(ins, 1, &empty_s, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(ins, 2, &empty_b, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_exec(ins, &err) == MS_STATUS_OK);
  CHECK(ms_sqlite_changes(db) == 1);
  CHECK(msstd_sqlite_stmt_close(ins, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(ins);

  void *sel = NULL;
  MsString ssql = str("SELECT s, b FROM t");
  CHECK(msstd_sqlite_prepare(db, &ssql, &sel, &err) == MS_STATUS_OK);
  ms_string_release(&ssql);
  uint8_t has_row = 0;
  CHECK(msstd_sqlite_stmt_step(sel, &has_row, &err) == MS_STATUS_OK && has_row == 1);
  int64_t t0 = 0, t1 = 0;
  CHECK(msstd_sqlite_col_type(sel, 0, &t0, &err) == MS_STATUS_OK && t0 == MS_SQLITE_TYPE_TEXT);
  CHECK(msstd_sqlite_col_type(sel, 1, &t1, &err) == MS_STATUS_OK && t1 == MS_SQLITE_TYPE_BLOB);
  MsString got_s = ms_string_empty();
  MsBytes got_b = {0};
  CHECK(msstd_sqlite_col_text(sel, 0, &got_s, &err) == MS_STATUS_OK && ms_string_length(&got_s) == 0);
  CHECK(msstd_sqlite_col_blob(sel, 1, &got_b, &err) == MS_STATUS_OK && got_b.len == 0);
  ms_string_release(&got_s);
  ms_bytes_free(&got_b);

  /* Early db close invalidates open statement without leaking. */
  CHECK(msstd_sqlite_close(db, &err) == MS_STATUS_OK);
  ms_sqlite_db_free(db);
  CHECK(msstd_sqlite_stmt_step(sel, &has_row, &err) == MS_STATUS_CLOSED);
  CHECK(msstd_sqlite_stmt_close(sel, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(sel);
  ms_err_release(&err);
}

static void test_guards_and_limits(void) {
  void *db = NULL;
  MsErr err = {0};
  MsString nul = ms_string_from_span(ms_span_of((const uint8_t *)"a\0b", 3));
  CHECK(msstd_sqlite_open(&nul, MS_SQLITE_OPEN_READWRITE_CREATE, 0, 0, 1, 0, &db, &err) == MS_STATUS_INVALID_INPUT);
  ms_string_release(&nul);
  ms_err_release(&err);

  MsString mem = str(":memory:");
  CHECK(msstd_sqlite_open(&mem, MS_SQLITE_OPEN_READWRITE_CREATE, 0, 0, 1, 0, &db, &err) == MS_STATUS_OK);
  ms_string_release(&mem);

  /* Multi-statement prepare rejected. */
  void *stmt = NULL;
  MsString multi = str("SELECT 1; SELECT 2;");
  CHECK(msstd_sqlite_prepare(db, &multi, &stmt, &err) == MS_STATUS_INVALID_INPUT);
  CHECK(stmt == NULL);
  ms_string_release(&multi);
  ms_err_release(&err);

  /* Invalid UTF-8 rejected on column_text. */
  MsString bad_utf8 = str("SELECT CAST(X'FFFE' AS TEXT)");
  CHECK(msstd_sqlite_prepare(db, &bad_utf8, &stmt, &err) == MS_STATUS_OK);
  ms_string_release(&bad_utf8);
  uint8_t has_row = 0;
  CHECK(msstd_sqlite_stmt_step(stmt, &has_row, &err) == MS_STATUS_OK && has_row == 1);
  MsString out = ms_string_empty();
  CHECK(msstd_sqlite_col_text(stmt, 0, &out, &err) == MS_STATUS_INVALID_DATA);
  ms_string_release(&out);
  ms_err_release(&err);
  CHECK(msstd_sqlite_stmt_close(stmt, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(stmt);

  /* Limits round trip. */
  int64_t prev = 0, cur = 0;
  CHECK(msstd_sqlite_limit(db, MS_SQLITE_LIMIT_CTES, 12, &prev, &err) == MS_STATUS_OK && prev >= 12);
  CHECK(msstd_sqlite_limit(db, MS_SQLITE_LIMIT_CTES, -1, &cur, &err) == MS_STATUS_OK && cur == 12);

  CHECK(msstd_sqlite_close(db, &err) == MS_STATUS_OK);
  ms_sqlite_db_free(db);
  ms_err_release(&err);
}

static void test_cache_offsets_and_snapshots(void) {
  void *db = NULL;
  MsErr err = {0};
  MsString mem = str(":memory:");
  CHECK(msstd_sqlite_open(&mem, MS_SQLITE_OPEN_READWRITE_CREATE, 0, 0, 1, 0, &db, &err) == MS_STATUS_OK);
  ms_string_release(&mem);

  /* Error offset & snippet on syntax error. */
  void *bad = NULL;
  MsString bad_sql = str("SELECT * FORM missing_tbl");
  CHECK(msstd_sqlite_prepare(db, &bad_sql, &bad, &err) != MS_STATUS_OK && bad == NULL);
  const MsSpan emsg = ms_span_of(err.text, (size_t)err.len);
  size_t pos = 0;
  CHECK(ms_span_find(emsg, ms_span_of_text("at offset 9"), &pos));
  CHECK(ms_span_find(emsg, ms_span_of_text("near \"FORM"), &pos));
  ms_string_release(&bad_sql);
  ms_err_release(&err);

  /* Statement cache hit returns the same underlying sqlite3_stmt* and handles reentrant checkout + eviction. */
  MsString q = str("SELECT 42");
  void *s1 = NULL;
  CHECK(msstd_sqlite_prepare_cached(db, &q, &s1, &err) == MS_STATUS_OK);
  sqlite3_stmt *raw1 = ((MsSqliteStmt *)s1)->stmt;
  CHECK(msstd_sqlite_stmt_close(s1, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(s1);

  void *s2 = NULL;
  CHECK(msstd_sqlite_prepare_cached(db, &q, &s2, &err) == MS_STATUS_OK);
  CHECK(((MsSqliteStmt *)s2)->stmt == raw1);
  /* Reentrant checkout of same SQL prepares a second distinct statement. */
  void *s3 = NULL;
  CHECK(msstd_sqlite_prepare_cached(db, &q, &s3, &err) == MS_STATUS_OK);
  CHECK(((MsSqliteStmt *)s3)->stmt != raw1);
  CHECK(msstd_sqlite_stmt_close(s3, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(s3);
  CHECK(msstd_sqlite_stmt_close(s2, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(s2);
  ms_string_release(&q);

  /* Eviction beyond MS_SQLITE_STMT_CACHE_MAX (64) without leaks. */
  for (int i = 0; i < 80; i++) {
    char buf[32];
    (void)snprintf(buf, sizeof buf, "SELECT %d", i);
    MsString sq = str(buf);
    void *si = NULL;
    CHECK(msstd_sqlite_prepare_cached(db, &sq, &si, &err) == MS_STATUS_OK);
    CHECK(msstd_sqlite_stmt_close(si, &err) == MS_STATUS_OK);
    ms_sqlite_stmt_free(si);
    ms_string_release(&sq);
  }
  CHECK(((MsSqliteDb *)db)->cache_count == MS_SQLITE_STMT_CACHE_MAX);

  /* Snapshot serialize & deserialize round-trip, read-only check, and corrupt rejection. */
  MsString ddl = str("CREATE TABLE kv (k TEXT PRIMARY KEY, v INT); INSERT INTO kv VALUES ('a', 7);");
  CHECK(msstd_sqlite_exec_script(db, &ddl, &err) == MS_STATUS_OK);
  ms_string_release(&ddl);

  MsString main_s = str("main");
  MsBytes snap = {0};
  CHECK(msstd_sqlite_snapshot(db, &main_s, &snap, &err) == MS_STATUS_OK && snap.len > 0);
  ms_string_release(&main_s);

  void *ro = NULL;
  CHECK(msstd_sqlite_open_snapshot(&snap, MS_SQLITE_OPEN_READONLY, 1, 0, &ro, &err) == MS_STATUS_OK);
  MsString ins = str("INSERT INTO kv VALUES ('b', 8)");
  CHECK(msstd_sqlite_exec_script(ro, &ins, &err) == MS_STATUS_READ_ONLY);
  ms_string_release(&ins);
  ms_err_release(&err);
  CHECK(msstd_sqlite_close(ro, &err) == MS_STATUS_OK);
  ms_sqlite_db_free(ro);
  ms_bytes_free(&snap);

  MsBytes junk = ms_bytes_from_span(ms_span_of_text("not a sqlite file at all!"));
  void *corrupt = NULL;
  CHECK(msstd_sqlite_open_snapshot(&junk, MS_SQLITE_OPEN_READWRITE_CREATE, 1, 0, &corrupt, &err) ==
        MS_STATUS_INVALID_DATA);
  CHECK(corrupt == NULL);
  ms_bytes_free(&junk);
  ms_err_release(&err);

  CHECK(msstd_sqlite_close(db, &err) == MS_STATUS_OK);
  ms_sqlite_db_free(db);
  ms_err_release(&err);
}

static void test_vec_and_policy(void) {
  void *db = NULL;
  MsErr err = {0};
  MsString mem = str(":memory:");
  CHECK(msstd_sqlite_open(&mem, MS_SQLITE_OPEN_READWRITE_CREATE, 0, 0, 1, 0, &db, &err) == MS_STATUS_OK);
  ms_string_release(&mem);

  /* Vector SQL functions. */
  const float a_vals[2] = {3.0f, 4.0f};
  const float b_vals[2] = {0.0f, 5.0f};
  const float c_vals[3] = {1.0f, 0.0f, 0.0f};
  MsBytes va = pack_f32_le(a_vals, 2);
  MsBytes vb = pack_f32_le(b_vals, 2);
  MsBytes vc = pack_f32_le(c_vals, 3);

  void *st = NULL;
  MsString vsql =
      str("SELECT vec_dims(?), vec_norm(?), vec_dot(?, ?), vec_cosine(?, ?), vec_distance_cosine(?, ?), "
          "vec_distance_l2(?, ?)");
  CHECK(msstd_sqlite_prepare(db, &vsql, &st, &err) == MS_STATUS_OK);
  ms_string_release(&vsql);
  CHECK(msstd_sqlite_bind_blob(st, 1, &va, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 2, &va, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 3, &va, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 4, &vb, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 5, &va, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 6, &vb, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 7, &va, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 8, &vb, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 9, &va, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 10, &vb, &err) == MS_STATUS_OK);

  uint8_t has_row = 0;
  CHECK(msstd_sqlite_stmt_step(st, &has_row, &err) == MS_STATUS_OK && has_row == 1);
  int64_t dims = 0;
  double norm = 0, dot = 0, cosv = 0, dcos = 0, dl2 = 0;
  CHECK(msstd_sqlite_col_int(st, 0, &dims, &err) == MS_STATUS_OK && dims == 2);
  CHECK(msstd_sqlite_col_float(st, 1, &norm, &err) == MS_STATUS_OK && fabs(norm - 5.0) < 1e-6);
  CHECK(msstd_sqlite_col_float(st, 2, &dot, &err) == MS_STATUS_OK && fabs(dot - 20.0) < 1e-6);
  CHECK(msstd_sqlite_col_float(st, 3, &cosv, &err) == MS_STATUS_OK && fabs(cosv - 0.8) < 1e-6);
  CHECK(msstd_sqlite_col_float(st, 4, &dcos, &err) == MS_STATUS_OK && fabs(dcos - 0.2) < 1e-6);
  CHECK(msstd_sqlite_col_float(st, 5, &dl2, &err) == MS_STATUS_OK && fabs(dl2 - sqrt(10.0)) < 1e-5);
  CHECK(msstd_sqlite_stmt_close(st, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(st);

  /* Dimension mismatch fails cleanly. */
  MsString mm_sql = str("SELECT vec_cosine(?, ?)");
  CHECK(msstd_sqlite_prepare(db, &mm_sql, &st, &err) == MS_STATUS_OK);
  ms_string_release(&mm_sql);
  CHECK(msstd_sqlite_bind_blob(st, 1, &va, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_bind_blob(st, 2, &vc, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_step(st, &has_row, &err) != MS_STATUS_OK);
  ms_err_release(&err);
  CHECK(msstd_sqlite_stmt_close(st, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(st);
  ms_bytes_free(&va);
  ms_bytes_free(&vb);
  ms_bytes_free(&vc);

  /* Declarative SqlPolicy authorizer + statement cache invalidation. */
  MsString ddl =
      str("CREATE TABLE pub (id INT); CREATE TABLE secret (id INT); INSERT INTO pub VALUES (1); INSERT INTO secret "
          "VALUES (9);");
  CHECK(msstd_sqlite_exec_script(db, &ddl, &err) == MS_STATUS_OK);
  ms_string_release(&ddl);

  MsString ins_sql = str("INSERT INTO pub VALUES (2)");
  CHECK(msstd_sqlite_prepare_cached(db, &ins_sql, &st, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_exec(st, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_close(st, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(st);
  CHECK(((MsSqliteDb *)db)->cache_count == 1);

  MsString allow_tbl = str("pub");
  MsString allow_fn = str("vec_dims");
  MsList tbls = {.ptr = (uint8_t *)&allow_tbl, .len = 1, .cap = 1};
  MsList fns = {.ptr = (uint8_t *)&allow_fn, .len = 1, .cap = 1};
  CHECK(msstd_sqlite_set_policy(db, 1, &tbls, 0, 0, 0, 0, &fns, &err) == MS_STATUS_OK);
  CHECK(((MsSqliteDb *)db)->cache_count == 0);
  ms_string_release(&allow_tbl);
  ms_string_release(&allow_fn);

  /* Cached INSERT is now rejected with EACCES. */
  st = NULL;
  CHECK(msstd_sqlite_prepare_cached(db, &ins_sql, &st, &err) == MS_STATUS_PERMISSION_DENIED);
  CHECK(st == NULL);
  ms_err_release(&err);

  /* Allowed table succeeds; disallowed table & function fail with EACCES. */
  MsString ok_q = str("SELECT id FROM pub");
  CHECK(msstd_sqlite_prepare_cached(db, &ok_q, &st, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_close(st, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(st);
  ms_string_release(&ok_q);

  MsString sec_q = str("SELECT id FROM secret");
  CHECK(msstd_sqlite_prepare_cached(db, &sec_q, &st, &err) == MS_STATUS_PERMISSION_DENIED);
  ms_string_release(&sec_q);
  ms_err_release(&err);

  MsString bad_fn = str("SELECT abs(-1)");
  CHECK(msstd_sqlite_prepare_cached(db, &bad_fn, &st, &err) == MS_STATUS_PERMISSION_DENIED);
  ms_string_release(&bad_fn);
  ms_err_release(&err);

  CHECK(msstd_sqlite_clear_policy(db, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_prepare_cached(db, &ins_sql, &st, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_exec(st, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_close(st, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(st);
  ms_string_release(&ins_sql);

  CHECK(msstd_sqlite_close(db, &err) == MS_STATUS_OK);
  ms_sqlite_db_free(db);
  ms_err_release(&err);
}

static void test_pool_lifecycle(void) {
  MsErr err = {0};
  void *pool = NULL;

  /* Reject :memory: and invalid max_readers. */
  MsString mem = str(":memory:");
  CHECK(msstd_sqlite_pool_open(&mem, 2, 0, 1, 1, 5000, &pool, &err) == MS_STATUS_INVALID_INPUT);
  ms_string_release(&mem);
  ms_err_release(&err);

  const char *tmp = getenv("TMPDIR");
  if (tmp == NULL || tmp[0] == '\0') tmp = getenv("TEMP");
  if (tmp == NULL || tmp[0] == '\0') tmp = getenv("TMP");
  if (tmp == NULL || tmp[0] == '\0') tmp = ".";

  char pbuf[512], walbuf[520], shmbuf[520];
  (void)snprintf(pbuf, sizeof pbuf, "%s/ms_sqlite_pool_unit_%ld.db", tmp, UNIT_PID());
  (void)snprintf(walbuf, sizeof walbuf, "%s-wal", pbuf);
  (void)snprintf(shmbuf, sizeof shmbuf, "%s-shm", pbuf);
  (void)remove(pbuf);
  (void)remove(walbuf);
  (void)remove(shmbuf);

  MsString path = str(pbuf);
  CHECK(msstd_sqlite_pool_open(&path, 0, 0, 1, 1, 5000, &pool, &err) == MS_STATUS_INVALID_INPUT);
  ms_err_release(&err);
  CHECK(msstd_sqlite_pool_open(&path, 65, 0, 1, 1, 5000, &pool, &err) == MS_STATUS_INVALID_INPUT);
  ms_err_release(&err);

  CHECK(msstd_sqlite_pool_open(&path, 2, 0, 1, 1, 5000, &pool, &err) == MS_STATUS_OK);
  ms_string_release(&path);

  /* Writer creates table and inserts; stray transaction rolled back on release. */
  void *w = NULL;
  CHECK(msstd_sqlite_pool_acquire_writer(pool, &w, &err) == MS_STATUS_OK);
  MsString init_sql = str("CREATE TABLE p (v INT); INSERT INTO p VALUES (10); BEGIN; INSERT INTO p VALUES (99);");
  CHECK(msstd_sqlite_exec_script(w, &init_sql, &err) == MS_STATUS_OK);
  ms_string_release(&init_sql);
  ms_sqlite_pool_release_writer(pool, w);

  /* Both readers can be checked out simultaneously; uncommitted row 99 was rolled back. */
  void *r1 = NULL, *r2 = NULL;
  CHECK(msstd_sqlite_pool_acquire_reader(pool, &r1, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_pool_acquire_reader(pool, &r2, &err) == MS_STATUS_OK);
  CHECK(r1 != r2);

  void *st = NULL;
  MsString cnt_sql = str("SELECT count(*) FROM p");
  CHECK(msstd_sqlite_prepare(r1, &cnt_sql, &st, &err) == MS_STATUS_OK);
  uint8_t has_row = 0;
  int64_t cnt = 0;
  CHECK(msstd_sqlite_stmt_step(st, &has_row, &err) == MS_STATUS_OK && has_row == 1);
  CHECK(msstd_sqlite_col_int(st, 0, &cnt, &err) == MS_STATUS_OK && cnt == 1);
  CHECK(msstd_sqlite_stmt_close(st, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(st);
  ms_string_release(&cnt_sql);

  /* Reader rejects writes. */
  MsString ro_ins = str("INSERT INTO p VALUES (20)");
  CHECK(msstd_sqlite_exec_script(r2, &ro_ins, &err) == MS_STATUS_READ_ONLY);
  ms_string_release(&ro_ins);
  ms_err_release(&err);

  ms_sqlite_pool_release_reader(pool, r1);
  ms_sqlite_pool_release_reader(pool, r2);

  /* Pool read policy applies to readers and clears cleanly. */
  MsString other = str("other_table");
  MsList tbls = {.ptr = (uint8_t *)&other, .len = 1, .cap = 1};
  MsList empty = {0};
  CHECK(msstd_sqlite_pool_set_read_policy(pool, 1, &tbls, 0, 0, 0, 0, &empty, &err) == MS_STATUS_OK);
  ms_string_release(&other);
  CHECK(msstd_sqlite_pool_acquire_reader(pool, &r1, &err) == MS_STATUS_OK);
  MsString deny_q = str("SELECT v FROM p");
  CHECK(msstd_sqlite_prepare(r1, &deny_q, &st, &err) == MS_STATUS_PERMISSION_DENIED);
  ms_err_release(&err);
  ms_sqlite_pool_release_reader(pool, r1);

  CHECK(msstd_sqlite_pool_clear_read_policy(pool, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_pool_acquire_reader(pool, &r1, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_prepare(r1, &deny_q, &st, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_stmt_close(st, &err) == MS_STATUS_OK);
  ms_sqlite_stmt_free(st);
  ms_string_release(&deny_q);
  ms_sqlite_pool_release_reader(pool, r1);

  /* Close wakes/rejects later acquires with EBADF. */
  CHECK(msstd_sqlite_pool_close(pool, &err) == MS_STATUS_OK);
  CHECK(msstd_sqlite_pool_acquire_reader(pool, &r1, &err) == MS_STATUS_CLOSED);
  ms_err_release(&err);
  ms_sqlite_pool_free(pool);

  (void)remove(pbuf);
  (void)remove(walbuf);
  (void)remove(shmbuf);
}

int main(void) {
  test_version_and_empty_binds();
  test_guards_and_limits();
  test_cache_offsets_and_snapshots();
  test_vec_and_policy();
  test_pool_lifecycle();
  return 0;
}
