/* runtime/std/sqlite_policy.c: declarative SQLite authorizer sandbox policy. */
#define _POSIX_C_SOURCE 200809L
#include "runtime/std/sqlite_internal.h"

#include <string.h>

#include "base/alloc.h"
#include "base/chars.h"
#include "base/list.h"

typedef struct PolicyList {
  char **items;
  size_t len;
} PolicyList;

struct MsSqlitePolicy {
  bool read_only;
  bool allow_pragma;
  bool allow_attach;
  bool allow_temp;
  bool allow_ddl;
  PolicyList allowed_tables;
  PolicyList allowed_functions;
};

static void policy_list_free(PolicyList *pl) {
  if (pl->items != NULL) {
    for (size_t i = 0; i < pl->len; i++) ms_free(pl->items[i]);
    ms_free(pl->items);
  }
  pl->items = NULL;
  pl->len = 0;
}

static bool policy_list_copy(const MsList *src, PolicyList *out, MsErr *err) {
  out->items = NULL;
  out->len = 0;
  if (src == NULL || src->len == 0) return true;
  const MsString *strs = (const MsString *)(const void *)src->ptr;
  out->items = ms_alloc_zeroed(src->len * sizeof(char *));
  out->len = src->len;
  for (size_t i = 0; i < src->len; i++) {
    const MsSpan sp = ms_string_span(&strs[i]);
    if (ms_sqlite_has_nul(sp)) {
      policy_list_free(out);
      (void)ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite policy: name contains NUL byte", err);
      return false;
    }
    char *copy = ms_alloc(sp.len + 1);
    if (sp.len > 0) __builtin_memcpy(copy, sp.ptr, sp.len);
    copy[sp.len] = '\0';
    out->items[i] = copy;
  }
  return true;
}

static bool policy_list_contains(const PolicyList *pl, const char *name) {
  if (name == NULL) return false;
  const MsSpan target = ms_span_of_text(name);
  for (size_t i = 0; i < pl->len; i++)
    if (ms_ascii_equal_fold(ms_span_of_text(pl->items[i]), target)) return true;
  return false;
}

static bool is_schema_table(const char *name) {
  if (name == NULL) return false;
  const MsSpan s = ms_span_of_text(name);
  return ms_ascii_equal_fold(s, ms_span_of_text("sqlite_master")) ||
         ms_ascii_equal_fold(s, ms_span_of_text("sqlite_schema")) ||
         ms_ascii_equal_fold(s, ms_span_of_text("sqlite_temp_master")) ||
         ms_ascii_equal_fold(s, ms_span_of_text("sqlite_temp_schema"));
}

static bool is_temp_action(int action) {
  switch (action) {
    case SQLITE_CREATE_TEMP_INDEX:
    case SQLITE_CREATE_TEMP_TABLE:
    case SQLITE_CREATE_TEMP_TRIGGER:
    case SQLITE_CREATE_TEMP_VIEW:
    case SQLITE_DROP_TEMP_INDEX:
    case SQLITE_DROP_TEMP_TABLE:
    case SQLITE_DROP_TEMP_TRIGGER:
    case SQLITE_DROP_TEMP_VIEW: return true;
    default: return false;
  }
}

static bool is_ddl_action(int action) {
  switch (action) {
    case SQLITE_CREATE_INDEX:
    case SQLITE_CREATE_TABLE:
    case SQLITE_CREATE_TRIGGER:
    case SQLITE_CREATE_VIEW:
    case SQLITE_CREATE_VTABLE:
    case SQLITE_DROP_INDEX:
    case SQLITE_DROP_TABLE:
    case SQLITE_DROP_TRIGGER:
    case SQLITE_DROP_VIEW:
    case SQLITE_DROP_VTABLE:
    case SQLITE_ALTER_TABLE:
    case SQLITE_REINDEX:
    case SQLITE_ANALYZE: return true;
    default: return false;
  }
}

static int policy_authorizer(void *userdata, int action, const char *arg1, const char *arg2, const char *db_name,
                             const char *trigger) {
  (void)trigger;
  const MsSqlitePolicy *p = userdata;
  if (p == NULL) return SQLITE_OK;
  if (action == SQLITE_SELECT || action == SQLITE_RECURSIVE) return SQLITE_OK;
  if (action == SQLITE_PRAGMA) return p->allow_pragma ? SQLITE_OK : SQLITE_DENY;
  if (action == SQLITE_ATTACH || action == SQLITE_DETACH) return p->allow_attach ? SQLITE_OK : SQLITE_DENY;
  if (is_temp_action(action)) return (p->allow_temp && !p->read_only) ? SQLITE_OK : SQLITE_DENY;
  if (is_ddl_action(action)) return (p->allow_ddl && !p->read_only) ? SQLITE_OK : SQLITE_DENY;
  if (action == SQLITE_FUNCTION) {
    if (p->allowed_functions.len == 0) return SQLITE_OK;
    return policy_list_contains(&p->allowed_functions, arg2) ? SQLITE_OK : SQLITE_DENY;
  }
  if (action == SQLITE_READ) {
    if (db_name != NULL && ms_ascii_equal_fold(ms_span_of_text(db_name), ms_span_of_text("temp")) && !p->allow_temp)
      return SQLITE_DENY;
    if (p->allowed_tables.len > 0) return policy_list_contains(&p->allowed_tables, arg1) ? SQLITE_OK : SQLITE_DENY;
    if (p->read_only && is_schema_table(arg1)) return SQLITE_OK;
    return SQLITE_OK;
  }
  if (action == SQLITE_INSERT || action == SQLITE_UPDATE || action == SQLITE_DELETE) {
    if (p->read_only) return SQLITE_DENY;
    if (p->allowed_tables.len > 0 && !policy_list_contains(&p->allowed_tables, arg1)) return SQLITE_DENY;
    return SQLITE_OK;
  }
  if (action == SQLITE_TRANSACTION || action == SQLITE_SAVEPOINT) return p->read_only ? SQLITE_DENY : SQLITE_OK;
  return SQLITE_DENY;
}

static void policy_free(MsSqlitePolicy *p) {
  if (p == NULL) return;
  policy_list_free(&p->allowed_tables);
  policy_list_free(&p->allowed_functions);
  ms_free(p);
}

void ms_sqlite_policy_free_locked(MsSqliteDb *d) {
  if (d == NULL || d->policy == NULL) return;
  if (d->db != NULL) (void)sqlite3_set_authorizer(d->db, NULL, NULL);
  policy_free(d->policy);
  d->policy = NULL;
}

uint8_t msstd_sqlite_set_policy(void *db_h, uint8_t read_only, const MsList *allowed_tables, uint8_t allow_pragma,
                                uint8_t allow_attach, uint8_t allow_temp, uint8_t allow_ddl,
                                const MsList *allowed_functions, MsErr *err) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return MS_STATUS_CLOSED;
  MsSqlitePolicy *pol = ms_alloc_zeroed(sizeof *pol);
  pol->read_only = read_only != 0;
  pol->allow_pragma = allow_pragma != 0;
  pol->allow_attach = allow_attach != 0;
  pol->allow_temp = allow_temp != 0;
  pol->allow_ddl = allow_ddl != 0;
  if (!policy_list_copy(allowed_tables, &pol->allowed_tables, err) ||
      !policy_list_copy(allowed_functions, &pol->allowed_functions, err)) {
    policy_free(pol);
    return MS_STATUS_INVALID_INPUT;
  }
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    policy_free(pol);
    return MS_STATUS_CLOSED;
  }
  /* Drain cached statements so previously prepared SQL cannot bypass the new authorizer policy. */
  ms_sqlite_cache_clear_locked(d);
  const int rc = sqlite3_set_authorizer(d->db, policy_authorizer, pol);
  if (rc != SQLITE_OK) {
    const uint8_t st = ms_sqlite_fail_db(d->db, rc, "set_policy", err);
    uv_mutex_unlock(&d->lock);
    policy_free(pol);
    return st;
  }
  policy_free(d->policy);
  d->policy = pol;
  uv_mutex_unlock(&d->lock);
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_clear_policy(void *db_h, MsErr *err) {
  MsSqliteDb *d = db_h;
  if (d == NULL) return MS_STATUS_CLOSED;
  uv_mutex_lock(&d->lock);
  if (d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  ms_sqlite_cache_clear_locked(d);
  const int rc = sqlite3_set_authorizer(d->db, NULL, NULL);
  const uint8_t st = rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(d->db, rc, "clear_policy", err);
  if (rc == SQLITE_OK) {
    policy_free(d->policy);
    d->policy = NULL;
  }
  uv_mutex_unlock(&d->lock);
  return st;
}
