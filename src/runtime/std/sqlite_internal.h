/* runtime/std/sqlite_internal.h: internal types and helpers shared by sqlite.c, sqlite_stmt.c, and sqlite_shape.c. */
#ifndef MS_RUNTIME_STD_SQLITE_INTERNAL_H
#define MS_RUNTIME_STD_SQLITE_INTERNAL_H

#include <sqlite3.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <uv.h>

#include "abi/abi.h"
#include "abi/err_text.h"
#include "abi/status.h"
#include "base/bytes.h"
#include "base/string.h"

enum { MS_SQLITE_STMT_CACHE_MAX = 64 };

typedef struct MsSqliteStmt MsSqliteStmt;
typedef struct MsSqliteCachedStmt MsSqliteCachedStmt;
typedef struct MsSqlitePolicy MsSqlitePolicy;

struct MsSqliteCachedStmt {
  sqlite3_stmt *stmt;
  char *sql;
  size_t sql_len;
  MsSqliteCachedStmt *prev;
  MsSqliteCachedStmt *next;
};

typedef struct MsSqliteDb {
  sqlite3 *db;
  _Atomic(sqlite3 *) raw_db;
  uv_mutex_t lock;
  MsSqliteStmt *stmts;
  MsSqliteCachedStmt *cache_head;
  MsSqliteCachedStmt *cache_tail;
  size_t cache_count;
  MsSqlitePolicy *policy;
  bool closed;
  bool use_pool;
} MsSqliteDb;

struct MsSqliteStmt {
  sqlite3_stmt *stmt;
  MsSqliteDb *db;
  MsSqliteStmt *prev;
  MsSqliteStmt *next;
  char *cache_sql;
  size_t cache_sql_len;
  bool cached;
  bool has_row;
};

/* Embed as the first field of pool jobs that support automatic cancellation via sqlite3_interrupt. */
typedef struct MsSqliteCancelCtx {
  MsSqliteDb *db;
  _Atomic(bool) cancelled;
} MsSqliteCancelCtx;

bool ms_sqlite_has_nul(MsSpan s);
bool ms_sqlite_is_memory_path(MsSpan path, bool uri);
const char *ms_sqlite_skip_trivia(const char *p, const char *end);
bool ms_sqlite_run(bool use_pool, void (*fn)(void *), void *job, MsErr *err, uint8_t *status_out);
bool ms_sqlite_run_cancelable(MsSqliteCancelCtx *ctx, void (*fn)(void *), void *job, MsErr *err, uint8_t *status_out);
void ms_sqlite_stmt_link_locked(MsSqliteDb *d, MsSqliteStmt *s);
void ms_sqlite_stmt_unlink_locked(MsSqliteStmt *s);
void ms_sqlite_cache_clear_locked(MsSqliteDb *d);
void ms_sqlite_register_vec(sqlite3 *db);
void ms_sqlite_policy_free_locked(MsSqliteDb *d);
uint8_t ms_sqlite_open_raw_sync(const char *path, int flags, bool wal, bool foreign_keys, bool is_memory, bool readonly,
                                int busy_timeout_ms, sqlite3 **db_out, MsErr *err);
MsSqliteDb *ms_sqlite_wrap_db(sqlite3 *db, bool use_pool);
uint8_t ms_sqlite_status_of(int rc, int extended);
uint8_t ms_sqlite_fail_db(sqlite3 *db, int rc, const char *op, MsErr *err);
uint8_t ms_sqlite_fail_sql(sqlite3 *db, int rc, const char *op, MsSpan sql, MsErr *err);
uint8_t ms_sqlite_fail_msg(uint8_t status, const char *msg, MsErr *err);
int ms_sqlite_find_param(sqlite3_stmt *stmt, MsSpan name);
uint8_t ms_sqlite_bind_text_raw(sqlite3 *db, sqlite3_stmt *stmt, int index, MsSpan span, MsErr *err);
uint8_t ms_sqlite_bind_blob_raw(sqlite3 *db, sqlite3_stmt *stmt, int index, MsSpan span, MsErr *err);
uint8_t ms_sqlite_col_text_raw(sqlite3_stmt *stmt, int col, MsString *out, MsErr *err);
uint8_t ms_sqlite_col_blob_raw(sqlite3_stmt *stmt, int col, MsBytes *out);
uint8_t msstd_sqlite_close(void *db_h, MsErr *err);
void ms_sqlite_db_free(void *db_h);
uint8_t msstd_sqlite_set_policy(void *db_h, uint8_t read_only, const MsList *allowed_tables, uint8_t allow_pragma,
                                uint8_t allow_attach, uint8_t allow_temp, uint8_t allow_ddl,
                                const MsList *allowed_functions, MsErr *err);
uint8_t msstd_sqlite_clear_policy(void *db_h, MsErr *err);

#endif
