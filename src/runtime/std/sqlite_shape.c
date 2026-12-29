/* runtime/std/sqlite_shape.c: shape-driven SQLite parameter binding and typed row decoding. */
#define _POSIX_C_SOURCE 200809L
#include "runtime/std/sqlite_internal.h"

#include <limits.h>
#include <stdatomic.h>
#include <string.h>

#include "abi/shape.h"
#include "base/alloc.h"
#include "base/cstr.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/map.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "runtime/core/map.h"
#include "runtime/core/unwind.h"
#include "runtime/std/shape_text.h"

#define AT(type, ptr) ((const type *)(const void *)(ptr))

/* Registered layout of `@std/db/sqlite.ms`'s `SqlValue` enum (Null, Integer, Real, Text, Blob). */
typedef struct SqlValueLayout {
  const MsTypeDesc *desc;
  uint32_t size;
  uint32_t tag_offset;
  bool byte_tag;
  uint32_t tags[5];
  int32_t payload_offset[5];
} SqlValueLayout;

static SqlValueLayout g_sql_value;
static _Atomic(uint32_t) g_sql_value_state; /* 0 = uninit, 1 = initing, 2 = ready */

static bool is_sql_value(const MsShapeTable *table, uint32_t idx, const SqlValueLayout **out) {
  if (atomic_load_explicit(&g_sql_value_state, memory_order_acquire) != 2) return false;
  const MsShapeHook *hook = ms_shape_hook(table, idx);
  if (hook != NULL && hook->desc == g_sql_value.desc) {
    *out = &g_sql_value;
    return true;
  }
  return false;
}

void msstd_sqlite_register_value(const MsShapeTable *table) {
  if (atomic_load_explicit(&g_sql_value_state, memory_order_acquire) == 2) return;
  const uint32_t root_idx = table->image->root;
  const MsShape *root = ms_shape_at(table, root_idx);
  const MsShapeHook *hook = ms_shape_hook(table, root_idx);
  if (root->kind != MS_SHAPE_ALTERNATIVE || root->count != 5 || hook == NULL || hook->desc == NULL) return;
  uint32_t expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&g_sql_value_state, &expected, 1, memory_order_acq_rel,
                                               memory_order_acquire)) {
    while (atomic_load_explicit(&g_sql_value_state, memory_order_acquire) != 2) {
    }
    return;
  }
  g_sql_value.desc = hook->desc;
  g_sql_value.size = root->size;
  g_sql_value.tag_offset = root->extra;
  g_sql_value.byte_tag = (root->flags & MS_SHAPE_BYTE_TAG) != 0;
  for (uint32_t i = 0; i < 5; i++) {
    const MsShapeMember *c = ms_shape_member(table, root->first + i);
    g_sql_value.tags[i] = c->tag;
    g_sql_value.payload_offset[i] = c->count > 0 ? (int32_t)ms_shape_member(table, c->first)->offset : 0;
  }
  atomic_store_explicit(&g_sql_value_state, 2, memory_order_release);
}

/* ---- parameter binding ---- */

static uint8_t bind_err_msg(uint8_t status, const char *prefix, const char *detail, MsErr *err) {
  if (err != NULL) {
    MsStrBuild sb = ms_strbuild_new();
    ms_strbuild_append_text(&sb, prefix);
    if (detail != NULL && detail[0] != '\0') ms_strbuild_append_text(&sb, detail);
    ms_err_set(err, ms_strbuild_finish(&sb));
  }
  return status;
}

typedef struct SubShapeBuf {
  _Alignas(8) uint8_t inline_buf[1024];
  uint8_t *heap;
  MsShapeTable table;
} SubShapeBuf;

static void sub_shape_init(SubShapeBuf *buf, const MsShapeTable *parent, uint32_t shape_idx) {
  const MsShapeImage *img = parent->image;
  size_t sz = (size_t)img->strings_at + (size_t)img->strings_size;
  const size_t shapes_end = (size_t)img->shapes_at + (size_t)img->shape_count * sizeof(MsShape);
  const size_t members_end = (size_t)img->members_at + (size_t)img->member_count * sizeof(MsShapeMember);
  if (shapes_end > sz) sz = shapes_end;
  if (members_end > sz) sz = members_end;
  buf->heap = sz > sizeof buf->inline_buf ? ms_alloc(sz) : NULL;
  uint8_t *mem = buf->heap != NULL ? buf->heap : buf->inline_buf;
  __builtin_memcpy(mem, img, sz);
  MsShapeImage *copy = (MsShapeImage *)(void *)mem;
  copy->root = shape_idx;
  MsShape *shapes = (MsShape *)(void *)(mem + copy->shapes_at);
  shapes[shape_idx].flags = (uint8_t)(shapes[shape_idx].flags & ~(uint8_t)MS_SHAPE_EMBEDDED);
  buf->table = (MsShapeTable){.image = copy, .hooks = parent->hooks, .defaults = parent->defaults};
}

static void sub_shape_free(SubShapeBuf *buf) {
  ms_free(buf->heap);
  buf->heap = NULL;
}

static bool alt_is_unit_enum(const MsShapeTable *table, const MsShape *s) {
  if (s->kind != MS_SHAPE_ALTERNATIVE || (s->flags & MS_SHAPE_JSON_TREE) != 0) return false;
  for (uint32_t i = 0; i < s->count; i++)
    if (ms_shape_member(table, s->first + i)->count != 0) return false;
  return true;
}

static bool is_json_shape(const MsShapeTable *table, const MsShape *s) {
  if ((s->flags & MS_SHAPE_JSON_FORM) != 0) return true;
  switch (s->kind) {
    case MS_SHAPE_RECORD:
    case MS_SHAPE_LIST:
    case MS_SHAPE_MAP:
    case MS_SHAPE_SET:
    case MS_SHAPE_ARRAY:
    case MS_SHAPE_BIGINT:
    case MS_SHAPE_DECIMAL:
    case MS_SHAPE_IP:
    case MS_SHAPE_CIDR: return true;
    case MS_SHAPE_ALTERNATIVE: return !alt_is_unit_enum(table, s);
    default: return false;
  }
}

static uint8_t bind_json_slot(sqlite3 *db, sqlite3_stmt *stmt, int idx, const MsShapeTable *table, uint32_t shape_idx,
                              const uint8_t *slot, MsErr *err) {
  const MsShape *s = ms_shape_at(table, shape_idx);
  MsOwnSlot own;
  const uint8_t *val = ms_own_gather(&own, table, s, slot);
  SubShapeBuf sub;
  sub_shape_init(&sub, table, shape_idx);
  MsString encoded = ms_string_empty();
  const uint8_t st = msstd_json_stringify(&sub.table, val, 0, 0, 0, 0, 1, 0, &encoded, err);
  sub_shape_free(&sub);
  ms_own_done(&own);
  if (st != MS_STATUS_OK) {
    ms_string_release(&encoded);
    return st;
  }
  const uint8_t bst = ms_sqlite_bind_text_raw(db, stmt, idx, ms_string_span(&encoded), err);
  ms_string_release(&encoded);
  return bst;
}

static uint8_t bind_slot(sqlite3 *db, sqlite3_stmt *stmt, int idx, const MsShapeTable *table, uint32_t shape_idx,
                         const uint8_t *slot, MsErr *err) {
  const MsShape *s = ms_shape_at(table, shape_idx);
  if (s->kind == MS_SHAPE_BORROW || s->kind == MS_SHAPE_SHARED)
    return bind_slot(db, stmt, idx, table, s->elem, *(const uint8_t *const *)(const void *)slot, err);
  const uint8_t *val = ms_shape_resolve(s, slot);
  if (s->kind == MS_SHAPE_OPTIONAL) {
    const uint8_t *inner = ms_shape_some(s, val);
    if (inner == NULL) {
      const int rc = sqlite3_bind_null(stmt, idx);
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    return bind_slot(db, stmt, idx, table, s->elem, inner, err);
  }
  const SqlValueLayout *lay = NULL;
  if (is_sql_value(table, shape_idx, &lay)) {
    const uint32_t tag =
        lay->byte_tag ? *(const uint8_t *)(val + lay->tag_offset) : (uint32_t)(*AT(int64_t, val + lay->tag_offset));
    if (tag == lay->tags[0]) {
      const int rc = sqlite3_bind_null(stmt, idx);
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    if (tag == lay->tags[1]) {
      const int rc = sqlite3_bind_int64(stmt, idx, *AT(int64_t, val + lay->payload_offset[1]));
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    if (tag == lay->tags[2]) {
      const int rc = sqlite3_bind_double(stmt, idx, *AT(double, val + lay->payload_offset[2]));
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    if (tag == lay->tags[3])
      return ms_sqlite_bind_text_raw(db, stmt, idx, ms_string_span(AT(MsString, val + lay->payload_offset[3])), err);
    if (tag == lay->tags[4])
      return ms_sqlite_bind_blob_raw(db, stmt, idx, ms_bytes_span(AT(MsBytes, val + lay->payload_offset[4])), err);
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite bind: invalid SqlValue tag", err);
  }
  if (is_json_shape(table, s)) return bind_json_slot(db, stmt, idx, table, shape_idx, slot, err);
  switch (s->kind) {
    case MS_SHAPE_VOID: {
      const int rc = sqlite3_bind_null(stmt, idx);
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    case MS_SHAPE_BOOL: {
      const int rc = sqlite3_bind_int64(stmt, idx, *val != 0 ? 1 : 0);
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    case MS_SHAPE_INT: {
      const int rc = sqlite3_bind_int64(stmt, idx, ms_shape_read_signed(s, val));
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    case MS_SHAPE_UINT: {
      const uint64_t u = ms_shape_read_unsigned(s, val);
      if (u > (uint64_t)INT64_MAX)
        return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite bind: unsigned integer exceeds Int64 range", err);
      const int rc = sqlite3_bind_int64(stmt, idx, (int64_t)u);
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    case MS_SHAPE_FLOAT: {
      const double dv = s->size == 4 ? (double)(*AT(float, val)) : *AT(double, val);
      const int rc = sqlite3_bind_double(stmt, idx, dv);
      return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
    }
    case MS_SHAPE_STRING: return ms_sqlite_bind_text_raw(db, stmt, idx, ms_string_span(AT(MsString, val)), err);
    case MS_SHAPE_BYTES: return ms_sqlite_bind_blob_raw(db, stmt, idx, ms_bytes_span(AT(MsBytes, val)), err);
    case MS_SHAPE_ALTERNATIVE: {
      const MsShapeMember *active = ms_shape_active_case(table, s, val);
      if (active->count != 0)
        return bind_err_msg(MS_STATUS_INVALID_INPUT, "sqlite bind: unsupported enum payload for ",
                            ms_shape_text(table, s->name), err);
      return ms_sqlite_bind_text_raw(db, stmt, idx, ms_span_of_text(ms_shape_text(table, active->name)), err);
    }
    default:
      return bind_err_msg(MS_STATUS_INVALID_INPUT, "sqlite bind: unsupported parameter type ",
                          ms_shape_text(table, s->name), err);
  }
}

static uint8_t bind_positional_count(sqlite3_stmt *stmt, size_t count, MsErr *err) {
  const int expected = sqlite3_bind_parameter_count(stmt);
  if ((int64_t)count != (int64_t)expected) {
    if (err != NULL) {
      MsStrBuild sb = ms_strbuild_new();
      ms_strbuild_append_text(&sb, "sqlite bind: expected ");
      ms_strbuild_append_u64(&sb, expected > 0 ? (uint64_t)expected : 0);
      ms_strbuild_append_text(&sb, " parameter(s), got ");
      ms_strbuild_append_u64(&sb, count);
      ms_err_set(err, ms_strbuild_finish(&sb));
    }
    return MS_STATUS_INVALID_INPUT;
  }
  return MS_STATUS_OK;
}

static MsMapLayout sqlite_map_layout(const MsShapeTable *table, const MsShape *shape) {
  const MsShape *k = ms_shape_at(table, shape->elem);
  const MsShape *v = ms_shape_at(table, shape->value);
  if (shape->extra != 0) return (MsMapLayout){shape->first, shape->count, shape->extra, k->size, v->size};
  return ms_map_layout_of(k->size, k->align, v->size, v->align);
}

static uint8_t bind_root(sqlite3 *db, sqlite3_stmt *stmt, const MsShapeTable *table, uint32_t shape_idx,
                         const uint8_t *slot, MsErr *err) {
  const MsShape *s = ms_shape_at(table, shape_idx);
  if (s->kind == MS_SHAPE_VOID || slot == NULL) return MS_STATUS_OK;
  if (s->kind == MS_SHAPE_BORROW || s->kind == MS_SHAPE_SHARED)
    return bind_root(db, stmt, table, s->elem, *(const uint8_t *const *)(const void *)slot, err);
  const uint8_t *val = ms_shape_resolve(s, slot);
  if (s->kind == MS_SHAPE_OPTIONAL) {
    const uint8_t *inner = ms_shape_some(s, val);
    if (inner != NULL) return bind_root(db, stmt, table, s->elem, inner, err);
    const MsShape *el = ms_shape_at(table, s->elem);
    if (el->kind == MS_SHAPE_VOID || el->kind == MS_SHAPE_LIST || el->kind == MS_SHAPE_ARRAY ||
        el->kind == MS_SHAPE_RECORD || el->kind == MS_SHAPE_MAP)
      return MS_STATUS_OK;
    const uint8_t cst = bind_positional_count(stmt, 1, err);
    if (cst != MS_STATUS_OK) return cst;
    const int rc = sqlite3_bind_null(stmt, 1);
    return rc == SQLITE_OK ? MS_STATUS_OK : ms_sqlite_fail_db(db, rc, "bind", err);
  }
  if (s->kind == MS_SHAPE_LIST) {
    const MsList *list = AT(MsList, val);
    const MsShape *el = ms_shape_at(table, s->elem);
    const uint8_t cst = bind_positional_count(stmt, list->len, err);
    if (cst != MS_STATUS_OK) return cst;
    for (size_t i = 0; i < list->len; i++) {
      const uint8_t st =
          bind_slot(db, stmt, (int)(i + 1), table, s->elem, (const uint8_t *)list->ptr + i * el->size, err);
      if (st != MS_STATUS_OK) return st;
    }
    return MS_STATUS_OK;
  }
  if (s->kind == MS_SHAPE_ARRAY) {
    const uint8_t cst = bind_positional_count(stmt, s->count, err);
    if (cst != MS_STATUS_OK) return cst;
    for (uint32_t i = 0; i < s->count; i++) {
      const uint8_t st = bind_slot(db, stmt, (int)(i + 1), table, s->elem, val + i * s->extra, err);
      if (st != MS_STATUS_OK) return st;
    }
    return MS_STATUS_OK;
  }
  if (s->kind == MS_SHAPE_RECORD && (s->flags & MS_SHAPE_JSON_FORM) == 0 && (s->flags & MS_SHAPE_NAME_ONLY) == 0) {
    const int expected = sqlite3_bind_parameter_count(stmt);
    uint32_t matched = 0;
    for (uint32_t i = 0; i < s->count; i++) {
      const MsShapeMember *f = ms_shape_member(table, s->first + i);
      const int idx = ms_sqlite_find_param(stmt, ms_span_of_text(ms_shape_text(table, f->name)));
      if (idx <= 0) continue;
      matched++;
      const uint8_t st = bind_slot(db, stmt, idx, table, f->shape, ms_shape_member_at(val, f), err);
      if (st != MS_STATUS_OK) return st;
    }
    if (expected > 0 && matched == 0)
      return bind_err_msg(MS_STATUS_INVALID_INPUT, "sqlite bind: no field of ", ms_shape_text(table, s->name), err);
    return MS_STATUS_OK;
  }
  if (s->kind == MS_SHAPE_MAP) {
    if (ms_shape_at(table, s->elem)->kind != MS_SHAPE_STRING)
      return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite bind: named parameter map keys must be String", err);
    const MsMap *map = AT(MsMap, val);
    const MsMapLayout lo = sqlite_map_layout(table, s);
    for (size_t i = 0; i < map->used; i++) {
      const uint8_t *e = map->slots + i * lo.stride;
      if ((*AT(uint64_t, e) & MS_MAP_LIVE) == 0) continue;
      const MsString *k = AT(MsString, e + lo.key_offset);
      const int idx = ms_sqlite_find_param(stmt, ms_string_span(k));
      if (idx <= 0) {
        if (err != NULL) {
          MsStrBuild sb = ms_strbuild_new();
          ms_strbuild_append_text(&sb, "sqlite bind: unknown named parameter '");
          ms_strbuild_append_string(&sb, k);
          ms_strbuild_append_byte(&sb, '\'');
          ms_err_set(err, ms_strbuild_finish(&sb));
        }
        return MS_STATUS_INVALID_INPUT;
      }
      const uint8_t st = bind_slot(db, stmt, idx, table, s->value, e + lo.value_offset, err);
      if (st != MS_STATUS_OK) return st;
    }
    return MS_STATUS_OK;
  }
  const uint8_t cst = bind_positional_count(stmt, 1, err);
  if (cst != MS_STATUS_OK) return cst;
  return bind_slot(db, stmt, 1, table, shape_idx, slot, err);
}

uint8_t msstd_sqlite_stmt_bind(const MsShapeTable *table, void *stmt_h, const void *value, void *out_unused,
                               MsErr *err) {
  (void)out_unused;
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  const uint8_t st = bind_root(d->db, s->stmt, table, table->image->root, (const uint8_t *)value, err);
  uv_mutex_unlock(&d->lock);
  return st;
}

/* ---- typed row decoding ---- */

static void write_opt_none(const MsShape *s, uint8_t *slot) {
  if ((s->flags & MS_SHAPE_STR_NICHE) != 0) {
    *(uint64_t *)(void *)slot = 0;
    *(uint64_t *)(void *)(slot + 8) = UINT64_C(2) << MS_STRING_TAG_SHIFT;
  } else if ((s->flags & (MS_SHAPE_HEAP_PAYLOAD | MS_SHAPE_NULLABLE)) != 0) {
    memset(slot, 0, s->size);
  } else {
    *slot = 0;
  }
}

static void write_tag(const MsShape *s, uint8_t *base, uint32_t tag) {
  if ((s->flags & MS_SHAPE_BYTE_TAG) != 0)
    *(uint8_t *)(void *)(base + s->extra) = (uint8_t)tag;
  else
    *(int64_t *)(void *)(base + s->extra) = (int64_t)tag;
}

static uint8_t write_signed(const MsShape *s, uint8_t *slot, int64_t v, MsErr *err) {
  if (s->size == 1) {
    if (v < INT8_MIN || v > INT8_MAX)
      return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite integer out of Int8 range", err);
    *(int8_t *)(void *)slot = (int8_t)v;
  } else if (s->size == 2) {
    if (v < INT16_MIN || v > INT16_MAX)
      return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite integer out of Int16 range", err);
    *(int16_t *)(void *)slot = (int16_t)v;
  } else if (s->size == 4) {
    if (v < INT32_MIN || v > INT32_MAX)
      return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite integer out of Int32 range", err);
    *(int32_t *)(void *)slot = (int32_t)v;
  } else {
    *(int64_t *)(void *)slot = v;
  }
  return MS_STATUS_OK;
}

static uint8_t write_unsigned(const MsShape *s, uint8_t *slot, int64_t v, MsErr *err) {
  if (v < 0)
    return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite negative integer cannot decode to unsigned type", err);
  const uint64_t u = (uint64_t)v;
  if (s->size == 1) {
    if (u > UINT8_MAX) return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite integer out of UInt8 range", err);
    *slot = (uint8_t)u;
  } else if (s->size == 2) {
    if (u > UINT16_MAX) return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite integer out of UInt16 range", err);
    *(uint16_t *)(void *)slot = (uint16_t)u;
  } else if (s->size == 4) {
    if (u > UINT32_MAX) return ms_sqlite_fail_msg(MS_STATUS_OUT_OF_RANGE, "sqlite integer out of UInt32 range", err);
    *(uint32_t *)(void *)slot = (uint32_t)u;
  } else {
    *(uint64_t *)(void *)slot = u;
  }
  return MS_STATUS_OK;
}

static uint8_t decode_col(sqlite3_stmt *stmt, int col, const MsShapeTable *table, uint32_t shape_idx, uint8_t *slot,
                          MsErr *err) {
  const MsShape *s = ms_shape_at(table, shape_idx);
  const int ctype = sqlite3_column_type(stmt, col);
  if (s->kind == MS_SHAPE_OPTIONAL) {
    if (ctype == SQLITE_NULL) {
      write_opt_none(s, slot);
      return MS_STATUS_OK;
    }
    if ((s->flags & MS_SHAPE_HEAP_PAYLOAD) != 0) {
      const MsShape *inner = ms_shape_at(table, s->elem);
      uint8_t *blk = ms_alloc_zeroed(inner->size);
      const uint8_t st = decode_col(stmt, col, table, s->elem, blk, err);
      if (st != MS_STATUS_OK) {
        ms_free(blk);
        return st;
      }
      *(uint8_t **)(void *)slot = blk;
      return MS_STATUS_OK;
    }
    if ((s->flags & MS_SHAPE_NULLABLE) != 0) return decode_col(stmt, col, table, s->elem, slot, err);
    const uint8_t st = decode_col(stmt, col, table, s->elem, slot + (int32_t)s->extra, err);
    if (st == MS_STATUS_OK) *slot = 1;
    return st;
  }
  const SqlValueLayout *lay = NULL;
  if (is_sql_value(table, shape_idx, &lay)) {
    memset(slot, 0, lay->size);
    if (ctype == SQLITE_NULL) {
      write_tag(s, slot, lay->tags[0]);
      return MS_STATUS_OK;
    }
    if (ctype == SQLITE_INTEGER) {
      write_tag(s, slot, lay->tags[1]);
      *(int64_t *)(void *)(slot + lay->payload_offset[1]) = sqlite3_column_int64(stmt, col);
      return MS_STATUS_OK;
    }
    if (ctype == SQLITE_FLOAT) {
      write_tag(s, slot, lay->tags[2]);
      *(double *)(void *)(slot + lay->payload_offset[2]) = sqlite3_column_double(stmt, col);
      return MS_STATUS_OK;
    }
    if (ctype == SQLITE_TEXT) {
      MsString str = ms_string_empty();
      const uint8_t st = ms_sqlite_col_text_raw(stmt, col, &str, err);
      if (st != MS_STATUS_OK) return st;
      write_tag(s, slot, lay->tags[3]);
      *(MsString *)(void *)(slot + lay->payload_offset[3]) = str;
      return MS_STATUS_OK;
    }
    MsBytes blob = {0};
    (void)ms_sqlite_col_blob_raw(stmt, col, &blob);
    write_tag(s, slot, lay->tags[4]);
    *(MsBytes *)(void *)(slot + lay->payload_offset[4]) = blob;
    return MS_STATUS_OK;
  }
  if (ctype == SQLITE_NULL)
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite NULL value for non-nullable target type", err);
  if (is_json_shape(table, s)) {
    if (ctype != SQLITE_TEXT && ctype != SQLITE_BLOB)
      return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected JSON text column", err);
    MsString text = ms_string_empty();
    uint8_t tst = MS_STATUS_OK;
    if (ctype == SQLITE_TEXT) {
      tst = ms_sqlite_col_text_raw(stmt, col, &text, err);
    } else {
      const void *ptr = sqlite3_column_blob(stmt, col);
      const int n = sqlite3_column_bytes(stmt, col);
      const MsSpan sp = n > 0 && ptr != NULL ? ms_span_of((const uint8_t *)ptr, (size_t)n) : ms_span_of(NULL, 0);
      if (!ms_utf8_is_valid(sp.ptr, sp.len))
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite JSON blob contains invalid UTF-8", err);
      text = ms_string_from_span(sp);
    }
    if (tst != MS_STATUS_OK) return tst;
    SubShapeBuf sub;
    sub_shape_init(&sub, table, shape_idx);
    uint8_t st = MS_STATUS_OK;
    if ((s->flags & MS_SHAPE_EMBEDDED) != 0) {
      _Alignas(16) uint8_t inline_out[64];
      uint8_t *heap_out = s->size > sizeof inline_out ? ms_alloc_zeroed(s->size) : NULL;
      uint8_t *tmp = heap_out != NULL ? heap_out : inline_out;
      if (heap_out == NULL && s->size > 0) memset(inline_out, 0, s->size);
      st = msstd_json_decode(&sub.table, &text, 0, 0, 0, 0, 0, 0, 1, tmp, err);
      if (st == MS_STATUS_OK) {
        uint32_t count = 0;
        const MsShapeMember *leaves = ms_shape_leaves(table, s, &count);
        for (uint32_t at = 0; at < count; at++) {
          __builtin_memcpy((uint8_t *)(uintptr_t)ms_shape_member_at(slot, &leaves[at]), tmp + leaves[at].tag,
                           leaves[at].count);
        }
      }
      ms_free(heap_out);
    } else {
      st = msstd_json_decode(&sub.table, &text, 0, 0, 0, 0, 0, 0, 1, slot, err);
    }
    sub_shape_free(&sub);
    ms_string_release(&text);
    return st;
  }
  switch (s->kind) {
    case MS_SHAPE_VOID: return MS_STATUS_OK;
    case MS_SHAPE_BOOL:
      if (ctype != SQLITE_INTEGER)
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected integer (0/1) for Bool column", err);
      *slot = sqlite3_column_int64(stmt, col) != 0 ? 1 : 0;
      return MS_STATUS_OK;
    case MS_SHAPE_INT:
      if (ctype != SQLITE_INTEGER)
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected integer column", err);
      return write_signed(s, slot, sqlite3_column_int64(stmt, col), err);
    case MS_SHAPE_UINT:
      if (ctype != SQLITE_INTEGER)
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected integer column for unsigned type", err);
      return write_unsigned(s, slot, sqlite3_column_int64(stmt, col), err);
    case MS_SHAPE_FLOAT:
      if (ctype != SQLITE_FLOAT && ctype != SQLITE_INTEGER)
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected numeric column for Float", err);
      if (s->size == 4)
        *(float *)(void *)slot = (float)sqlite3_column_double(stmt, col);
      else
        *(double *)(void *)slot = sqlite3_column_double(stmt, col);
      return MS_STATUS_OK;
    case MS_SHAPE_STRING:
      if (ctype != SQLITE_TEXT)
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected text column for String", err);
      return ms_sqlite_col_text_raw(stmt, col, (MsString *)(void *)slot, err);
    case MS_SHAPE_BYTES:
      if (ctype != SQLITE_BLOB)
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected blob column for Bytes", err);
      return ms_sqlite_col_blob_raw(stmt, col, (MsBytes *)(void *)slot);
    case MS_SHAPE_ALTERNATIVE: {
      if (ctype != SQLITE_TEXT)
        return ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite expected text column for enum", err);
      MsString text = ms_string_empty();
      const uint8_t tst = ms_sqlite_col_text_raw(stmt, col, &text, err);
      if (tst != MS_STATUS_OK) return tst;
      const MsSpan span = ms_string_span(&text);
      for (uint32_t i = 0; i < s->count; i++) {
        const MsShapeMember *c = ms_shape_member(table, s->first + i);
        if (c->count == 0 && ms_span_equal(span, ms_span_of_text(ms_shape_text(table, c->name)))) {
          memset(slot, 0, s->size);
          write_tag(s, slot, c->tag);
          ms_string_release(&text);
          return MS_STATUS_OK;
        }
      }
      ms_string_release(&text);
      return bind_err_msg(MS_STATUS_INVALID_DATA, "sqlite unknown enum case for ", ms_shape_text(table, s->name), err);
    }
    default:
      return bind_err_msg(MS_STATUS_INVALID_DATA, "sqlite unsupported decode target type ",
                          ms_shape_text(table, s->name), err);
  }
}

static int find_column(sqlite3_stmt *stmt, int ncols, const char *name) {
  for (int i = 0; i < ncols; i++) {
    const char *cname = sqlite3_column_name(stmt, i);
    if (cname != NULL && ms_cstr_equal(cname, name)) return i;
  }
  return -1;
}

static void drop_init_fields(const MsShapeTable *table, const MsShape *rec, uint8_t *base, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    const MsShapeMember *f = ms_shape_member(table, rec->first + i);
    const MsShapeHook *fh = ms_shape_hook(table, f->shape);
    if (fh != NULL && fh->desc != NULL) ms_slot_drop(fh->desc, base + (int32_t)f->offset);
  }
}

static uint8_t decode_record(sqlite3_stmt *stmt, const MsShapeTable *table, const MsShape *rec, uint8_t *base,
                             MsErr *err) {
  const int ncols = sqlite3_column_count(stmt);
  memset(base, 0, (rec->flags & MS_SHAPE_BOXED) != 0 ? rec->value : rec->size);
  for (uint32_t i = 0; i < rec->count; i++) {
    const uint32_t mem_idx = rec->first + i;
    const MsShapeMember *f = ms_shape_member(table, mem_idx);
    const char *fname = ms_shape_text(table, f->name);
    uint8_t *fslot = base + (int32_t)f->offset;
    const int col = find_column(stmt, ncols, fname);
    if (col < 0) {
      const MsShape *fs = ms_shape_at(table, f->shape);
      if ((f->flags & MS_SHAPE_MEMBER_DEFAULT) != 0 && table->defaults != NULL && table->defaults[mem_idx] != NULL) {
        table->defaults[mem_idx](fslot, base);
        if (ms_unwinding()) {
          drop_init_fields(table, rec, base, i);
          return MS_STATUS_FAILED;
        }
        continue;
      }
      if (fs->kind == MS_SHAPE_OPTIONAL) {
        write_opt_none(fs, fslot);
        continue;
      }
      if (fs->kind == MS_SHAPE_VOID) continue;
      drop_init_fields(table, rec, base, i);
      if (err != NULL) {
        MsStrBuild sb = ms_strbuild_new();
        ms_strbuild_append_text(&sb, "sqlite missing column '");
        ms_strbuild_append_text(&sb, fname);
        ms_strbuild_append_text(&sb, "' for ");
        ms_strbuild_append_text(&sb, ms_shape_text(table, rec->name));
        ms_err_set(err, ms_strbuild_finish(&sb));
      }
      return MS_STATUS_INVALID_DATA;
    }
    const uint8_t st = decode_col(stmt, col, table, f->shape, fslot, err);
    if (st != MS_STATUS_OK) {
      drop_init_fields(table, rec, base, i);
      return st;
    }
  }
  return MS_STATUS_OK;
}

uint8_t msstd_sqlite_stmt_row(const MsShapeTable *table, void *stmt_h, void *out, MsErr *err) {
  MsSqliteStmt *s = stmt_h;
  if (s == NULL || s->db == NULL) return MS_STATUS_CLOSED;
  MsSqliteDb *d = s->db;
  uv_mutex_lock(&d->lock);
  if (s->stmt == NULL || d->closed || d->db == NULL) {
    uv_mutex_unlock(&d->lock);
    return MS_STATUS_CLOSED;
  }
  if (!s->has_row) {
    uv_mutex_unlock(&d->lock);
    return ms_sqlite_fail_msg(MS_STATUS_INVALID_INPUT, "sqlite statement has no active row; call step() first", err);
  }
  const uint32_t root_idx = table->image->root;
  const MsShape *root = ms_shape_at(table, root_idx);
  uint8_t st = MS_STATUS_OK;
  if (root->kind == MS_SHAPE_RECORD && (root->flags & MS_SHAPE_JSON_FORM) == 0 &&
      (root->flags & MS_SHAPE_NAME_ONLY) == 0) {
    if ((root->flags & MS_SHAPE_BOXED) != 0) {
      uint8_t *blk = ms_alloc_zeroed(root->value);
      st = decode_record(s->stmt, table, root, blk, err);
      if (st != MS_STATUS_OK)
        ms_free(blk);
      else
        *(uint8_t **)out = blk;
    } else {
      st = decode_record(s->stmt, table, root, (uint8_t *)out, err);
    }
  } else {
    if (sqlite3_column_count(s->stmt) < 1)
      st = ms_sqlite_fail_msg(MS_STATUS_INVALID_DATA, "sqlite query returned zero columns", err);
    else
      st = decode_col(s->stmt, 0, table, root_idx, (uint8_t *)out, err);
  }
  uv_mutex_unlock(&d->lock);
  return st;
}
