/* Unit test of the shape walkers on hand-built tables. */
#include <stdio.h>
#include <stdlib.h>

#include "base/list.h"
#include "base/map.h"
#include "runtime/core/fault.h"
#include "runtime/core/unwind.h"
#include "runtime/std/shape_text.h"

enum { MAX_SHAPES = 16, MAX_MEMBERS = 16, MAX_STRINGS = 512 };
typedef struct Builder {
  MsShape shapes[MAX_SHAPES];
  MsShapeMember members[MAX_MEMBERS];
  char strings[MAX_STRINGS];
  uint32_t shape_count, member_count, string_size;
  uint8_t *image;
} Builder;

static uint32_t text(Builder *b, const char *v) {
  const uint32_t at = b->string_size;
  while (*v != 0) b->strings[b->string_size++] = *v++;
  b->strings[b->string_size++] = 0;
  return at;
}
static uint32_t shape(Builder *b, MsShape v) {
  b->shapes[b->shape_count] = v;
  return b->shape_count++;
}
static uint32_t scalar(Builder *b, MsShapeKind kind, uint32_t size) {
  return shape(b, (MsShape){.kind = (uint8_t)kind,
                            .size = size,
                            .align = (uint16_t)(size == 0  ? 1
                                                : size > 8 ? 8
                                                           : size),
                            .name = MS_SHAPE_NONE,
                            .elem = MS_SHAPE_NONE,
                            .value = MS_SHAPE_NONE});
}
static uint32_t member(Builder *b, const char *name, uint32_t sh, uint32_t off) {
  b->members[b->member_count] = (MsShapeMember){.name = text(b, name), .shape = sh, .offset = off};
  return b->member_count++;
}
static MsShapeTable finish(Builder *b, uint32_t root) {
  const size_t sa = sizeof(MsShapeImage), ma = sa + b->shape_count * sizeof(MsShape),
               ta = ma + b->member_count * sizeof(MsShapeMember);
  b->image = calloc(1, ta + b->string_size);
  const MsShapeImage hdr = {.magic = MS_SHAPE_MAGIC,
                            .shapes_at = (uint32_t)sa,
                            .shape_count = b->shape_count,
                            .members_at = (uint32_t)ma,
                            .member_count = b->member_count,
                            .strings_at = (uint32_t)ta,
                            .strings_size = b->string_size,
                            .root = root};
  __builtin_memcpy(b->image, &hdr, sizeof hdr);
  __builtin_memcpy(b->image + sa, b->shapes, b->shape_count * sizeof(MsShape));
  __builtin_memcpy(b->image + ma, b->members, b->member_count * sizeof(MsShapeMember));
  __builtin_memcpy(b->image + ta, b->strings, b->string_size);
  return (MsShapeTable){.image = (const MsShapeImage *)(const void *)b->image};
}

static int failures;
static void expect(const char *what, MsString *actual, const char *wanted) {
  const MsSpan got = ms_string_span(actual);
  if (!ms_span_is_text(got, wanted)) {
    printf("FAIL %s: got '%.*s', wanted '%s'\n", what, (int)got.len, (const char *)got.ptr, wanted);
    failures++;
  }
  ms_string_release(actual);
}

typedef struct {
  MsString name;
  int64_t age;
} Person;
static void test_record(void) {
  Builder b = {0};
  const uint32_t ss = scalar(&b, MS_SHAPE_STRING, sizeof(MsString)), is = scalar(&b, MS_SHAPE_INT, 8);
  const uint32_t first = member(&b, "name", ss, offsetof(Person, name));
  member(&b, "age", is, offsetof(Person, age));
  const MsShapeTable t = finish(&b, shape(&b, (MsShape){.kind = MS_SHAPE_RECORD,
                                                        .size = sizeof(Person),
                                                        .align = 8,
                                                        .name = text(&b, "Person"),
                                                        .first = first,
                                                        .count = 2,
                                                        .elem = MS_SHAPE_NONE,
                                                        .value = MS_SHAPE_NONE}));
  Person p = {.name = ms_string_from_span(ms_span_of_text("Al")), .age = 3};
  MsString out;
  ms_shape_text_of(&t, &p, true, &out);
  expect("record repr", &out, "Person(name: \"Al\", age: 3)");
  ms_shape_text_of(&t, &p, false, &out);
  expect("record plain", &out, "Person(age: 3, name: Al)");
  ms_string_release(&p.name);
  free(b.image);
}

static void test_list_and_optional(void) {
  Builder b = {0};
  const uint32_t ss = scalar(&b, MS_SHAPE_STRING, sizeof(MsString));
  const uint32_t opt = shape(&b, (MsShape){.kind = MS_SHAPE_OPTIONAL,
                                           .flags = MS_SHAPE_NULLABLE,
                                           .size = sizeof(MsString),
                                           .align = 8,
                                           .name = MS_SHAPE_NONE,
                                           .elem = ss,
                                           .value = MS_SHAPE_NONE});
  const MsShapeTable t = finish(&b, shape(&b, (MsShape){.kind = MS_SHAPE_LIST,
                                                        .size = sizeof(MsList),
                                                        .align = 8,
                                                        .name = MS_SHAPE_NONE,
                                                        .elem = opt,
                                                        .value = MS_SHAPE_NONE}));
  MsString items[2] = {ms_string_from_span(ms_span_of_text("a")), {0}};
  MsList list = {.ptr = (uint8_t *)(void *)items, .len = 2, .cap = 2};
  MsString out;
  ms_shape_text_of(&t, &list, false, &out);
  expect("list plain", &out, "[some(a), null]");
  ms_shape_text_of(&t, &list, true, &out);
  expect("list repr", &out, "[some(\"a\"), null]");
  free(b.image);
}

typedef struct {
  int64_t tag, radius;
} Figure;
static void test_alternative(void) {
  Builder b = {0};
  const uint32_t cf = member(&b, "radius", scalar(&b, MS_SHAPE_INT, 8), offsetof(Figure, radius));
  const uint32_t circle = member(&b, "Circle", MS_SHAPE_NONE, 0);
  b.members[circle].first = cf;
  b.members[circle].count = 1;
  const uint32_t dot = member(&b, "Dot", MS_SHAPE_NONE, 0);
  b.members[dot].tag = 1;
  const MsShapeTable t = finish(&b, shape(&b, (MsShape){.kind = MS_SHAPE_ALTERNATIVE,
                                                        .size = sizeof(Figure),
                                                        .align = 8,
                                                        .name = text(&b, "Figure"),
                                                        .first = circle,
                                                        .count = 2,
                                                        .elem = MS_SHAPE_NONE,
                                                        .value = MS_SHAPE_NONE}));
  Figure v = {.tag = 0, .radius = 2};
  MsString out;
  ms_shape_text_of(&t, &v, true, &out);
  expect("alternative repr", &out, "Circle(radius: 2)");
  ms_shape_text_of(&t, &v, false, &out);
  expect("alternative plain", &out, "Figure.Circle(2)");
  v.tag = 1;
  ms_shape_text_of(&t, &v, false, &out);
  expect("bare case", &out, "Figure.Dot");
  free(b.image);
}

extern void msrt_string_replace_take(MsString *s, const MsString *old, const MsString *replacement, MsString *out);

static void test_string_replace_take_alias(void) {
  MsString s = ms_string_from_span(ms_span_of_text("0123456789abcdef_0123456789abcdef"));
  MsString old_view = ms_string_view(ms_span_of(s.owned, 16));
  MsString rep = ms_string_from_span(ms_span_of_text("X"));
  MsString out = {0};
  msrt_string_replace_take(&s, &old_view, &rep, &out);
  expect("replace_take aliased old", &out, "X_X");
  ms_string_release(&rep);

  MsString s2 = ms_string_from_span(ms_span_of_text("aaaaaaaaaaaaaaaa_bbbbbbbbbbbbbbbb"));
  MsString old2 = ms_string_from_span(ms_span_of_text("aaaaaaaaaaaaaaaa"));
  MsString rep_view = ms_string_view(ms_span_of(s2.owned + 17, 16));
  MsString out2 = {0};
  msrt_string_replace_take(&s2, &old2, &rep_view, &out2);
  expect("replace_take aliased replacement", &out2, "bbbbbbbbbbbbbbbb_bbbbbbbbbbbbbbbb");
  ms_string_release(&old2);
}

extern int32_t msstd_jr_map_op(int32_t op, void *slot, const void *t, int64_t ki, int64_t vi, int64_t count, void *a,
                               void *b);

static int g_key_drops;
static int g_val_drops;
static int64_t panic_hash(const uint8_t *p) {
  (void)p;
  ms_fault_post_text(MS_FAULT_KIND_FAULT, "hash boom");
  return 0;
}
static uint8_t panic_eq(const uint8_t *a, const uint8_t *b) {
  (void)a;
  (void)b;
  return 0;
}
static void count_key_drop(uint8_t *p) {
  (void)p;
  g_key_drops++;
}
static void count_val_drop(uint8_t *p) {
  (void)p;
  g_val_drops++;
}

typedef struct {
  const MsShapeTable *table;
  int64_t vi;
} MapOpUnwindCase;

static void run_map_op_unwind_case(void *ctx) {
  const MapOpUnwindCase *c = ctx;
  MsMap slot = {0};
  int64_t k = 42, v = 99;
  (void)msstd_jr_map_op(0, &slot, c->table, 0, c->vi, 1, NULL, NULL);
  const int32_t rc = msstd_jr_map_op(1, &slot, c->table, 0, c->vi, 0, &k, c->vi < 0 ? &k : &v);
  if (rc != -1 || ms_unwinding() || slot.len != 0 || g_key_drops != 1 || (c->vi >= 0 && g_val_drops != 1)) {
    printf("FAIL jr_map_op unwind (vi=%lld): rc=%d unw=%d len=%zu kd=%d vd=%d\n", (long long)c->vi, rc,
           (int)ms_unwinding(), slot.len, g_key_drops, g_val_drops);
    failures++;
  }
  (void)msstd_jr_map_op(2, &slot, c->table, 0, c->vi, 0, NULL, NULL);
  ms_shield_exit();
  msrt_unwinding_resume();
}

static void test_jr_map_op_unwind(void) {
  ms_map_set_unwinding(ms_unwinding);
  static const MsTypeDesc key_desc = {
      .size = 8, .align = 8, .kind = MS_KIND_CUSTOM, .drop = count_key_drop, .eq = panic_eq, .hash = panic_hash};
  static const MsTypeDesc val_desc = {.size = 8, .align = 8, .kind = MS_KIND_CUSTOM, .drop = count_val_drop};
  static const MsShapeHook hooks[2] = {{.desc = &key_desc}, {.desc = &val_desc}};
  Builder b = {0};
  (void)scalar(&b, MS_SHAPE_INT, 8);
  (void)scalar(&b, MS_SHAPE_INT, 8);
  MsShapeTable t = finish(&b, 0);
  t.hooks = hooks;

  g_key_drops = 0;
  g_val_drops = 0;
  MsFaultText msg = {0};
  MapOpUnwindCase c1 = {.table = &t, .vi = -1};
  if (ms_guard_call(run_map_op_unwind_case, &c1, &msg) != MS_GUARD_FAULT || g_key_drops != 1) {
    printf("FAIL jr_map_op set unwind: drops=%d\n", g_key_drops);
    failures++;
  }
  ms_fault_text_free(&msg);

  g_key_drops = 0;
  g_val_drops = 0;
  msg = (MsFaultText){0};
  MapOpUnwindCase c2 = {.table = &t, .vi = 1};
  if (ms_guard_call(run_map_op_unwind_case, &c2, &msg) != MS_GUARD_FAULT || g_key_drops != 1 || g_val_drops != 1) {
    printf("FAIL jr_map_op map unwind: kdrops=%d vdrops=%d\n", g_key_drops, g_val_drops);
    failures++;
  }
  ms_fault_text_free(&msg);
  free(b.image);
}

static void test_array(void) {
  Builder b = {0};
  const uint32_t i32 = scalar(&b, MS_SHAPE_INT, 4);
  const uint32_t inline_arr = shape(&b, (MsShape){.kind = MS_SHAPE_ARRAY,
                                                  .align = 4,
                                                  .size = 12,
                                                  .name = MS_SHAPE_NONE,
                                                  .first = MS_SHAPE_NONE,
                                                  .count = 3,
                                                  .elem = i32,
                                                  .value = 12,
                                                  .extra = 4});
  const uint32_t boxed_arr = shape(&b, (MsShape){.kind = MS_SHAPE_ARRAY,
                                                 .flags = MS_SHAPE_BOXED,
                                                 .align = 8,
                                                 .size = 8,
                                                 .name = MS_SHAPE_NONE,
                                                 .first = MS_SHAPE_NONE,
                                                 .count = 2,
                                                 .elem = i32,
                                                 .value = 8,
                                                 .extra = 4});
  const MsShapeTable t = finish(&b, inline_arr);
  int32_t elems[3] = {10, -2, 7};
  MsString out = ms_string_empty();
  ms_shape_text_at(&t, inline_arr, elems, false, &out);
  expect("array inline text", &out, "[10, -2, 7]");
  const int32_t *ptr = elems;
  ms_shape_text_at(&t, boxed_arr, &ptr, false, &out);
  expect("array boxed text", &out, "[10, -2]");
  free(b.image);
}

int main(void) {
  test_record();
  test_list_and_optional();
  test_array();
  test_alternative();
  test_string_replace_take_alias();
  test_jr_map_op_unwind();
  if (failures == 0) printf("shape unit: ok\n");
  return failures == 0 ? 0 : 1;
}
