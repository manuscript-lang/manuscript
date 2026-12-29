/* runtime/std/sqlite_unit.c: unit tests for vendored SQLite 3 runtime primitives. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>

#include "abi/abi.h"
#include "abi/err_text.h"
#include "abi/status.h"
#include "base/bytes.h"
#include "base/cstr.h"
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
uint8_t msstd_sqlite_col_text(void *stmt_h, int64_t index, MsString *out, MsErr *err);
uint8_t msstd_sqlite_col_blob(void *stmt_h, int64_t index, MsBytes *out, MsErr *err);
uint8_t msstd_sqlite_limit(void *db_h, int64_t id, int64_t value, int64_t *out, MsErr *err);
uint8_t msstd_sqlite_prepare_cached(void *db_h, const MsString *sql, void **out, MsErr *err);
uint8_t msstd_sqlite_snapshot(void *db_h, const MsString *schema, MsBytes *out, MsErr *err);
uint8_t msstd_sqlite_open_snapshot(const MsBytes *data, int64_t mode, uint8_t foreign_keys, int64_t busy_timeout_ms,
                                   void **out, MsErr *err);

#define CHECK(cond)                                                                          \
  do {                                                                                       \
    if (!(cond)) {                                                                           \
      (void)fprintf(stderr, "sqlite_unit failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      exit(1);                                                                               \
    }                                                                                        \
  } while (0)

static MsString str(const char *s) { return ms_string_from_span(ms_span_of_text(s)); }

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

int main(void) {
  test_version_and_empty_binds();
  test_guards_and_limits();
  test_cache_offsets_and_snapshots();
  return 0;
}
