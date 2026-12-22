/* Unit test of the shape walkers on hand-built tables. */
#include <stdio.h>
#include <stdlib.h>

#include "base/list.h"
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

int main(void) {
  test_record();
  test_list_and_optional();
  test_alternative();
  test_string_replace_take_alias();
  if (failures == 0) printf("shape unit: ok\n");
  return failures == 0 ? 0 : 1;
}
