/* runtime/std/sqlite_internal.h: internal types and helpers shared by sqlite.c, sqlite_stmt.c, and sqlite_shape.c. */
#ifndef MS_RUNTIME_STD_SQLITE_INTERNAL_H
#define MS_RUNTIME_STD_SQLITE_INTERNAL_H

#include <sqlite3.h>
#include <stdbool.h>
#include <stdint.h>
#include <uv.h>

#include "abi/abi.h"
#include "abi/err_text.h"
#include "abi/status.h"
#include "base/bytes.h"
#include "base/string.h"

typedef struct MsSqliteStmt MsSqliteStmt;

typedef struct MsSqliteDb {
  sqlite3 *db;
  uv_mutex_t lock;
  MsSqliteStmt *stmts;
  bool closed;
  bool use_pool;
} MsSqliteDb;

struct MsSqliteStmt {
  sqlite3_stmt *stmt;
  MsSqliteDb *db;
  MsSqliteStmt *prev;
  MsSqliteStmt *next;
  bool has_row;
};

bool ms_sqlite_has_nul(MsSpan s);
const char *ms_sqlite_skip_trivia(const char *p, const char *end);
bool ms_sqlite_run(bool use_pool, void (*fn)(void *), void *job, MsErr *err, uint8_t *status_out);
void ms_sqlite_stmt_link_locked(MsSqliteDb *d, MsSqliteStmt *s);
void ms_sqlite_stmt_unlink_locked(MsSqliteStmt *s);
uint8_t ms_sqlite_status_of(int rc, int extended);
uint8_t ms_sqlite_fail_db(sqlite3 *db, int rc, const char *op, MsErr *err);
uint8_t ms_sqlite_fail_msg(uint8_t status, const char *msg, MsErr *err);
int ms_sqlite_find_param(sqlite3_stmt *stmt, MsSpan name);
uint8_t ms_sqlite_bind_text_raw(sqlite3 *db, sqlite3_stmt *stmt, int index, MsSpan span, MsErr *err);
uint8_t ms_sqlite_bind_blob_raw(sqlite3 *db, sqlite3_stmt *stmt, int index, MsSpan span, MsErr *err);
uint8_t ms_sqlite_col_text_raw(sqlite3_stmt *stmt, int col, MsString *out, MsErr *err);
uint8_t ms_sqlite_col_blob_raw(sqlite3_stmt *stmt, int col, MsBytes *out);

#endif
