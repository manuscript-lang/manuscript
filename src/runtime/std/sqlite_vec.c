/* runtime/std/sqlite_vec.c: built-in SQLite vector similarity & distance SQL functions over packed LE float32 BLOBs. */
#define _POSIX_C_SOURCE 200809L
#include "runtime/std/sqlite_internal.h"

#include <math.h>
#include <string.h>

static float read_f32_le(const uint8_t *p) {
  const uint32_t bits = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  float v = 0.0f;
  __builtin_memcpy(&v, &bits, sizeof v);
  return v;
}

static bool read_vec_arg(sqlite3_context *ctx, sqlite3_value *val, const uint8_t **ptr_out, size_t *dims_out) {
  const int t = sqlite3_value_type(val);
  if (t == SQLITE_NULL) {
    sqlite3_result_null(ctx);
    return false;
  }
  if (t != SQLITE_BLOB) {
    sqlite3_result_error(ctx, "vec: expected packed float32 BLOB", -1);
    return false;
  }
  const int n = sqlite3_value_bytes(val);
  if (n < 0 || (n % 4) != 0) {
    sqlite3_result_error(ctx, "vec: BLOB byte length must be a multiple of 4 (float32)", -1);
    return false;
  }
  *ptr_out = (const uint8_t *)sqlite3_value_blob(val);
  *dims_out = (size_t)n / 4u;
  return true;
}

static bool read_vec_pair(sqlite3_context *ctx, sqlite3_value **argv, const uint8_t **a_out, const uint8_t **b_out,
                          size_t *dims_out) {
  if (sqlite3_value_type(argv[0]) == SQLITE_NULL || sqlite3_value_type(argv[1]) == SQLITE_NULL) {
    sqlite3_result_null(ctx);
    return false;
  }
  size_t da = 0, db = 0;
  if (!read_vec_arg(ctx, argv[0], a_out, &da) || !read_vec_arg(ctx, argv[1], b_out, &db)) return false;
  if (da != db) {
    sqlite3_result_error(ctx, "vec: vector dimensions do not match", -1);
    return false;
  }
  *dims_out = da;
  return true;
}

static void fn_vec_dims(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  (void)argc;
  const uint8_t *p = NULL;
  size_t dims = 0;
  if (!read_vec_arg(ctx, argv[0], &p, &dims)) return;
  sqlite3_result_int64(ctx, (sqlite3_int64)dims);
}

static void fn_vec_norm(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  (void)argc;
  const uint8_t *p = NULL;
  size_t dims = 0;
  if (!read_vec_arg(ctx, argv[0], &p, &dims)) return;
  double sum = 0.0;
  for (size_t i = 0; i < dims; i++) {
    const double x = (double)read_f32_le(p + i * 4u);
    sum += x * x;
  }
  sqlite3_result_double(ctx, sqrt(sum));
}

static void fn_vec_dot(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  (void)argc;
  const uint8_t *a = NULL, *b = NULL;
  size_t dims = 0;
  if (!read_vec_pair(ctx, argv, &a, &b, &dims)) return;
  double sum = 0.0;
  for (size_t i = 0; i < dims; i++) sum += (double)read_f32_le(a + i * 4u) * (double)read_f32_le(b + i * 4u);
  sqlite3_result_double(ctx, sum);
}

static double compute_cosine(const uint8_t *a, const uint8_t *b, size_t dims) {
  double dot = 0.0, na = 0.0, nb = 0.0;
  for (size_t i = 0; i < dims; i++) {
    const double xa = (double)read_f32_le(a + i * 4u);
    const double xb = (double)read_f32_le(b + i * 4u);
    dot += xa * xb;
    na += xa * xa;
    nb += xb * xb;
  }
  const double denom = sqrt(na) * sqrt(nb);
  if (denom == 0.0) return 0.0;
  double c = dot / denom;
  if (c > 1.0) c = 1.0;
  if (c < -1.0) c = -1.0;
  return c;
}

static void fn_vec_cosine(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  (void)argc;
  const uint8_t *a = NULL, *b = NULL;
  size_t dims = 0;
  if (!read_vec_pair(ctx, argv, &a, &b, &dims)) return;
  sqlite3_result_double(ctx, compute_cosine(a, b, dims));
}

static void fn_vec_distance_cosine(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  (void)argc;
  const uint8_t *a = NULL, *b = NULL;
  size_t dims = 0;
  if (!read_vec_pair(ctx, argv, &a, &b, &dims)) return;
  sqlite3_result_double(ctx, 1.0 - compute_cosine(a, b, dims));
}

static void fn_vec_distance_l2(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
  (void)argc;
  const uint8_t *a = NULL, *b = NULL;
  size_t dims = 0;
  if (!read_vec_pair(ctx, argv, &a, &b, &dims)) return;
  double sum = 0.0;
  for (size_t i = 0; i < dims; i++) {
    const double d = (double)read_f32_le(a + i * 4u) - (double)read_f32_le(b + i * 4u);
    sum += d * d;
  }
  sqlite3_result_double(ctx, sqrt(sum));
}

void ms_sqlite_register_vec(sqlite3 *db) {
  if (db == NULL) return;
  const int flags = SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS;
  (void)sqlite3_create_function_v2(db, "vec_dims", 1, flags, NULL, fn_vec_dims, NULL, NULL, NULL);
  (void)sqlite3_create_function_v2(db, "vec_norm", 1, flags, NULL, fn_vec_norm, NULL, NULL, NULL);
  (void)sqlite3_create_function_v2(db, "vec_dot", 2, flags, NULL, fn_vec_dot, NULL, NULL, NULL);
  (void)sqlite3_create_function_v2(db, "vec_cosine", 2, flags, NULL, fn_vec_cosine, NULL, NULL, NULL);
  (void)sqlite3_create_function_v2(db, "vec_distance_cosine", 2, flags, NULL, fn_vec_distance_cosine, NULL, NULL, NULL);
  (void)sqlite3_create_function_v2(db, "vec_distance_l2", 2, flags, NULL, fn_vec_distance_l2, NULL, NULL, NULL);
}
