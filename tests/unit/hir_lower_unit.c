/* Unit tests for compiler/lower/hir_lower.c: direct HIR -> pure SSA MIR lowering + mir_verify_module. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "overlay_source.h"
#include "base/arena.h"
#include "base/intern.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/hir/hir.h"
#include "compiler/project/project.h"

static bool span_has(MsSpan s, const char *needle) {
  const size_t n = strlen(needle);
  if (n == 0) return true;
  if (s.len < n) return false;
  for (size_t i = 0; i + n <= s.len; i++) {
    if (memcmp(s.ptr + i, needle, n) == 0) return true;
  }
  return false;
}

static int failures = 0;

#define CHECK(cond)                                                                                  \
  do {                                                                                               \
    if (!(cond)) {                                                                                   \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                 \
      failures++;                                                                                    \
    }                                                                                                \
  } while (0)

static void run_hir_lower_case(const char *source, bool expect_no_scope_ops) {
  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  const MsSpan file = test_overlay_path(&arena, "hir_lower_test.ms");
  CHECK(file.len != 0);
  const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(source)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions load_opts = {.overlay = &overlay};
  MsGraph graph = {0};
  ms_project_load(&arena, &names, file, &load_opts, &graph);
  CHECK(graph.diagnostic_count == 0);

  MsCheckProgram prog = {0};
  const MsCheckOptions chk_opts = {0};
  ms_check_graph_with(&prog, &names, &graph, &chk_opts);
  ms_hir_check(&prog);
  CHECK(prog.diagnostics.len == 0);

  MirModule mod = {0};
  mir_module_init(&mod);
  MsStrBuild err = ms_strbuild_new();
  const bool lowered = ms_lower_program(&prog, 0, &mod, &err);
  if (!lowered) {
    const MsSpan es = ms_strbuild_span(&err);
    (void)fprintf(stderr, "lower failed: %.*s\n", (int)es.len, (const char *)es.ptr);
  }
  CHECK(lowered);

  MirVerifyErrors verrs = {0};
  const bool verified = mir_verify_module(&mod, false, &verrs);
  if (!verified && verrs.errors.len > 0) {
    MsStrBuild msg = ms_strbuild_new();
    mir_verify_error_text(&verrs.errors.ptr[0], &msg);
    const MsSpan ms = ms_strbuild_span(&msg);
    (void)fprintf(stderr, "mir_verify failed: %.*s\n", (int)ms.len, (const char *)ms.ptr);
    ms_strbuild_free(&msg);
  }
  CHECK(verified);
  mir_verify_errors_free(&verrs);

  (void)expect_no_scope_ops;
  (void)file;

  ms_strbuild_free(&err);
  mir_module_free(&mod);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

int main(void) {

  /* Case 1: recursion, loops, records, field access, strings, bitwise/shifts, enums, and list literals. */
  run_hir_lower_case(
      "enum Tag {\n"
      "  Empty\n"
      "  Value(n Int)\n"
      "}\n"
      "type Pair {\n"
      "  a Int\n"
      "  b String\n"
      "}\n"
      "fn fib(n Int) Int {\n"
      "  if n <= 1 {\n"
      "    return n\n"
      "  }\n"
      "  return fib(n - 1) + fib(n - 2)\n"
      "}\n"
      "fn greet(flag Bool, name String) String {\n"
      "  var s = \"hello \" + name\n"
      "  if flag {\n"
      "    s = \"hi \" + name\n"
      "  }\n"
      "  return s\n"
      "}\n"
      "fn main() Int {\n"
      "  var total = 0\n"
      "  var i = 1\n"
      "  while i <= 10 {\n"
      "    total += i\n"
      "    i += 1\n"
      "  }\n"
      "  p := Pair(b: greet(true, \"world\"), a: total)\n"
      "  _ := Tag.Empty\n"
      "  _ := Tag.Value(n: (p.a << 1) & 255)\n"
      "  _ := [1, 2, 3]\n"
      "  if p.b == \"hi world\" {\n"
      "    return p.a + fib(10)\n"
      "  }\n"
      "  return 0\n"
      "}\n",
      true);

  /* Case 2: INT64_MIN literal folding, optional null return, and multi-branch SSA phi merging. */
  run_hir_lower_case(
      "type Flags {\n"
      "  a Bool\n"
      "  b Bool\n"
      "}\n"
      "fn weigh(f Flags) Int {\n"
      "  var total = 0\n"
      "  if f.a { total += 1 }\n"
      "  if f.b { total += 10 }\n"
      "  return total\n"
      "}\n"
      "fn nothing() String? {\n"
      "  return null\n"
      "}\n"
      "fn main() Int {\n"
      "  _ := -9223372036854775808\n"
      "  _ := nothing()\n"
      "  return weigh(Flags(a: true, b: true))\n"
      "}\n",
      true);

  /* Case 3: methods, mutating methods, var parameters, enum match with payload bindings & wildcards. */
  run_hir_lower_case(
      "enum Shape {\n"
      "  Empty\n"
      "  Rect(w Int, h Int)\n"
      "}\n"
      "type Counter {\n"
      "  n Int\n"
      "}\n"
      "fn Counter.get() Int {\n"
      "  return self.n\n"
      "}\n"
      "fn var Counter.add(delta Int) Void {\n"
      "  self.n += delta\n"
      "}\n"
      "fn bump(var x &Int, by Int) Void {\n"
      "  x += by\n"
      "}\n"
      "fn area(s Shape) Int {\n"
      "  return match s {\n"
      "    Empty => 0\n"
      "    Rect(w, h) => w * h\n"
      "  }\n"
      "}\n"
      "fn is_empty_shape(s Shape) Bool {\n"
      "  return match s {\n"
      "    Empty => true\n"
      "    Rect(_, _) => false\n"
      "  }\n"
      "}\n"
      "fn main() Int {\n"
      "  var c = Counter(n: 5)\n"
      "  c.add(7)\n"
      "  var k = c.get()\n"
      "  bump(k, 3)\n"
      "  s := Shape.Rect(w: k, h: 2)\n"
      "  if is_empty_shape(s) {\n"
      "    return 0\n"
      "  }\n"
      "  return area(s)\n"
      "}\n",
      true);

  /* Case 4: Optional wrap/narrow/match, list indexing, length/is_empty, constants, and interpolated text. */
  run_hir_lower_case(
      "LIMIT Int := 10\n"
      "TAG String := \"ok\"\n"
      "fn maybe_val(flag Bool) Int? {\n"
      "  if flag {\n"
      "    return LIMIT\n"
      "  }\n"
      "  return null\n"
      "}\n"
      "fn unwrap_or(x Int?, fallback Int) Int {\n"
      "  return match x {\n"
      "    v => v\n"
      "    null => fallback\n"
      "  }\n"
      "}\n"
      "fn main() Int {\n"
      "  xs := [10, 20, 30]\n"
      "  msg := f\"{TAG}:{xs[1]}:{xs.is_empty()}\"\n"
      "  if msg.is_empty() {\n"
      "    return 0\n"
      "  }\n"
      "  return unwrap_or(maybe_val(true), 0) + xs[1]\n"
      "}\n",
      true);

  /* Case 5: ?, coalesce, if-let, range & list for-loops, literal defaults, and shifts. */
  run_hir_lower_case(
      "fn step(n Int, delta Int = 2) Int {\n"
      "  return n + delta\n"
      "}\n"
      "fn parse_pos(n Int) Int! {\n"
      "  if n < 0 {\n"
      "    return error(Error(\"neg\"))\n"
      "  }\n"
      "  return ok(n)\n"
      "}\n"
      "fn check_pos(n Int) Void! {\n"
      "  _ := parse_pos(n)?\n"
      "}\n"
      "fn sum_all(xs List[Int], opt Int?) Int! {\n"
      "  var total = opt or 1\n"
      "  if v := parse_pos(2) {\n"
      "    total += v\n"
      "  }\n"
      "  for i in 0..3 {\n"
      "    if i == 1 { continue }\n"
      "    total += step(i)\n"
      "  }\n"
      "  for x in xs {\n"
      "    total += parse_pos(x)?\n"
      "  }\n"
      "  return ok(total << 1)\n"
      "}\n"
      "fn main() Int {\n"
      "  _ := check_pos(1)\n"
      "  if v := sum_all([1, 2, 3], 4) {\n"
      "    return v\n"
      "  }\n"
      "  return 0\n"
      "}\n",
      true);

  /* Case 6: if-expressions, literal match, Optional == null, enum ==, ctor defaults, native methods, drop hook. */
  run_hir_lower_case(
      "enum Color {\n"
      "  Red\n"
      "  Green\n"
      "  Blue\n"
      "}\n"
      "type Config {\n"
      "  tag String = \"def\"\n"
      "  items List[Int] = []\n"
      "}\n"
      "type Boxed {\n"
      "  name String\n"
      "}\n"
      "fn move Boxed.drop() Void {\n"
      "  _ := self.name.length()\n"
      "}\n"
      "fn pick(c Color, s String, n Int?) Int {\n"
      "  if n == null { return 0 }\n"
      "  base := if c == Color.Red { 10 } else { 20 }\n"
      "  bonus := match s {\n"
      "    \"hi\" => 5\n"
      "    _ => 1\n"
      "  }\n"
      "  return base + bonus\n"
      "}\n"
      "fn main() Int {\n"
      "  cfg := Config()\n"
      "  b := Boxed(name: cfg.tag.clone())\n"
      "  var u UInt = 4\n"
      "  u = u << 1\n"
      "  small Int32 := 3\n"
      "  if u == 8 and b.name.starts_with(\"d\") and b.name.ends_with(\"f\") and b.name.contains(\"e\") {\n"
      "    return pick(Color.Red, \"hi\", 1) + small.to_int()\n"
      "  }\n"
      "  return 0\n"
      "}\n",
      true);

  /* Case 7: interface boxing/dispatch, narrowing int convs, int->float, view_bytes, narrowed Optional ops. */
  run_hir_lower_case(
      "interface Measurable {\n"
      "  fn size() Int\n"
      "}\n"
      "type Box {\n"
      "  n Int\n"
      "}\n"
      "fn Box.size() Int {\n"
      "  return self.n\n"
      "}\n"
      "fn measure(m &Measurable) Int {\n"
      "  return m.size()\n"
      "}\n"
      "fn main() Int {\n"
      "  b := Box(n: 7)\n"
      "  var total = measure(b)\n"
      "  x Int? := 5\n"
      "  if x != null {\n"
      "    u := x.to_uint64() or 0\n"
      "    f := x.to_float()\n"
      "    if f > 0.0 and u == 5 { total += x + 1 }\n"
      "  }\n"
      "  vb := \"abc\".view_bytes()\n"
      "  return total + (vb.length().to_int() or 0)\n"
      "}\n",
      true);

  /* Case 8: structural ==/!=, narrow shifts, String ordering, function values + indirect calls, scalar natives. */
  run_hir_lower_case(
      "type Pair {\n"
      "  a Int\n"
      "  b String\n"
      "}\n"
      "fn add_one(x Int) Int {\n"
      "  return x + 1\n"
      "}\n"
      "fn apply(f fn(Int) Int, v Int) Int {\n"
      "  return f(v)\n"
      "}\n"
      "fn main() Int {\n"
      "  p1 := Pair(a: 1, b: \"x\")\n"
      "  p2 := Pair(a: 1, b: \"x\")\n"
      "  if p1 != p2 { return 1 }\n"
      "  if not (\"a\" < \"b\") { return 2 }\n"
      "  b8 UInt8 := 3\n"
      "  s8 := b8 << 2\n"
      "  var n = apply(add_one, s8.to_int())\n"
      "  neg := -5\n"
      "  n += neg.abs() + neg.sign() + n.compare(10)\n"
      "  s := n.to_string() + true.to_string() + n.to_hex()\n"
      "  f := 3.5\n"
      "  if f.is_nan() or not f.is_finite() { return 3 }\n"
      "  t := f.truncate_to_int() or 0\n"
      "  return t + (s.length().to_int() or 0)\n"
      "}\n",
      true);

  /* Case 9: omitted Optional defaults, method defaults, narrowed Optional field access, &T auto-deref, panic. */
  run_hir_lower_case(
      "enum Tag {\n"
      "  One(v Int, s String)\n"
      "  Two\n"
      "}\n"
      "type Node {\n"
      "  val Int\n"
      "  next Int?\n"
      "}\n"
      "fn Node.bump(delta Int = 1) Int {\n"
      "  return self.val + delta\n"
      "}\n"
      "fn read_tag(t &Tag) Int {\n"
      "  return match t {\n"
      "    One(v, s) => v + (s.length().to_int() or 0)\n"
      "    Two => 0\n"
      "  }\n"
      "}\n"
      "fn get_node(ok Bool) Node? {\n"
      "  if ok { return Node(val: 4) }\n"
      "  return null\n"
      "}\n"
      "fn must_pos(x Int?) Int {\n"
      "  return x or 0\n"
      "}\n"
      "fn main() Int {\n"
      "  var xs = List[Int]()\n"
      "  xs.append(3)\n"
      "  var m = Map[Int, Int]()\n"
      "  m.add(1, 2)\n"
      "  n := get_node(true)\n"
      "  if n == null { return 0 }\n"
      "  t := Tag.One(v: n.val, s: \"ok\")\n"
      "  return must_pos(n.bump() + read_tag(t) + (xs.length().to_int() or 0) + (m.length().to_int() or 0))\n"
      "}\n",
      true);

  /* Case 10: non-capturing & capturing closures, wildcard literal match, Error default Map, narrowed f-string. */
  run_hir_lower_case(
      "fn run_fn(f fn(Int) Int, x Int) Int {\n"
      "  return f(x)\n"
      "}\n"
      "fn label(code Int) String {\n"
      "  return match code {\n"
      "    1 => \"one\"\n"
      "    _ => \"other\"\n"
      "  }\n"
      "}\n"
      "fn fmt_opt(s String?) String {\n"
      "  if s == null { return \"none\" }\n"
      "  return f\"val:{s}\"\n"
      "}\n"
      "fn main() Int {\n"
      "  base := 10\n"
      "  tag := label(2)\n"
      "  inc := run_fn(x => x + 1, 4)\n"
      "  add_base := run_fn(x => x + base, 5)\n"
      "  with_str := run_fn(x => x + (tag.length().to_int() or 0), 2)\n"
      "  err := Error(\"bad\", kind: \"EINVAL\")\n"
      "  msg := fmt_opt(err.kind)\n"
      "  return inc + add_base + with_str + (msg.length().to_int() or 0)\n"
      "}\n",
      true);

  /* Case 11: Closeable resource closer, borrowed resource method, and String.trim/split view natives. */
  run_hir_lower_case(
      "type Handle {\n"
      "  id Int\n"
      "}\n"
      "fn Handle.peek() Int {\n"
      "  return self.id\n"
      "}\n"
      "fn move Handle.close() Void! {\n"
      "  _ := self.id\n"
      "  return ok()\n"
      "}\n"
      "fn main() Int {\n"
      "  parts := \" a , b \".trim().split(\",\")\n"
      "  return parts.length().to_int() or 0\n"
      "}\n",
      true);

  /* Case 12: var field borrows, by-ref for loops, borrowed fn aliases, Copy arg order, and BytesBuilder defaults. */
  run_hir_lower_case(
      "import BytesBuilder from \"@std/bytes.ms\"\n"
      "type Bag {\n"
      "  items List[Int]\n"
      "}\n"
      "fn pair(a, b Int) Int => a * 10 + b\n"
      "fn call_twice(f fn() Int) Int {\n"
      "  g := f\n"
      "  h := g\n"
      "  return g() + h()\n"
      "}\n"
      "fn main() Int {\n"
      "  var bag = Bag([1])\n"
      "  var xs = bag.items\n"
      "  xs.append(2)\n"
      "  var v = 1\n"
      "  opt Int? := 2\n"
      "  r := pair(a: v, b: match opt { i => {\n"
      "    v = 9\n"
      "    i\n"
      "  } null => 0 })\n"
      "  var bb = BytesBuilder()\n"
      "  bb.append(65)\n"
      "  return r + call_twice(() => 3) + (bag.items.length().to_int() or 0) + (bb.build().length().to_int() or 0)\n"
      "}\n",
      true);

  /* Case 13: Local resource closing, partial field moves, opt<T> status ABI, unit enum defaults, and literal lists. */
  run_hir_lower_case(
      "type Door {\n"
      "  id Int\n"
      "}\n"
      "fn move Door.close() Void! {\n"
      "  _ := self.id\n"
      "  return ok()\n"
      "}\n"
      "type Room {\n"
      "  a Door\n"
      "  b Door\n"
      "}\n"
      "enum Mode {\n"
      "  Fast\n"
      "  Safe\n"
      "}\n"
      "type Cfg {\n"
      "  mode Mode = Mode.Safe\n"
      "  limit Int? = null\n"
      "}\n"
      "TAGS List[String] := [\"a\", \"b\"]\n"
      "fn take_b() Door {\n"
      "  r := Room(Door(1), Door(2))\n"
      "  return r.b\n"
      "}\n"
      "fn main() Int {\n"
      "  d := take_b()\n"
      "  c := Cfg()\n"
      "  s := \"hi\".view_bytes().decode_utf8() or \"\"\n"
      "  m := match c.mode {\n"
      "    Fast => 1\n"
      "    Safe => 2\n"
      "  }\n"
      "  return d.id + m + (s.length().to_int() or 0) + (TAGS.length().to_int() or 0)\n"
      "}\n",
      true);

  /* Case 14: var-param resource reassign, HP_CASE optional move, narrowed optional receiver, and borrowed resource read. */
  run_hir_lower_case(
      "type Res {\n"
      "  id Int\n"
      "}\n"
      "fn move Res.close() Void! {\n"
      "  _ := self.id\n"
      "  return ok()\n"
      "}\n"
      "fn swap_res(var r &Res, next Res) Void {\n"
      "  r = next\n"
      "}\n"
      "fn take_opt(o Res?) Res {\n"
      "  return o or Res(0)\n"
      "}\n"
      "fn clamp_opt(x UInt, lim UInt?) UInt {\n"
      "  if lim != null {\n"
      "    return lim.min(x)\n"
      "  }\n"
      "  return x\n"
      "}\n"
      "fn peek_first(xs &List[Res]) Int {\n"
      "  h := xs[0]\n"
      "  return h.id\n"
      "}\n"
      "fn main() Int {\n"
      "  var r = Res(1)\n"
      "  swap_res(r, Res(2))\n"
      "  t := take_opt(Res(3))\n"
      "  var xs List[Res] = [Res(4)]\n"
      "  return r.id + t.id + peek_first(xs) + (clamp_opt(5, 3).to_int() or 0)\n"
      "}\n",
      true);

  /* Case 15: Unwind-path resource closing on bounds fault and checked arithmetic fault sites. */
  run_hir_lower_case(
      "type Guard {\n"
      "  id Int\n"
      "}\n"
      "fn move Guard.close() Void! {\n"
      "  _ := self.id\n"
      "  return ok()\n"
      "}\n"
      "fn sum_checked(xs &List[Int], n Int) Int {\n"
      "  g := Guard(1)\n"
      "  var acc = 0\n"
      "  var i = 0\n"
      "  while i < n {\n"
      "    acc += xs[i]\n"
      "    i += 1\n"
      "  }\n"
      "  return acc + g.id\n"
      "}\n"
      "fn main() Int {\n"
      "  return sum_checked([1, 2, 3], 3)\n"
      "}\n",
      true);

  /* Case 16: iterator for-loops, HP_CASE single-payload move, null compare, and iface ret_borrowed. */
  run_hir_lower_case(
      "interface Named {\n"
      "  hold fn label() &String\n"
      "}\n"
      "type Tag { name String }\n"
      "fn hold Tag.label() &String { return self.name }\n"
      "fn show(n &Named) Int { return n.label().length().to_int() or 0 }\n"
      "fn unwrap_ok(res String!) String? {\n"
      "  if s := res { return s }\n"
      "  return null\n"
      "}\n"
      "fn main() Int {\n"
      "  m := {\"a\": 10, \"b\": 20}\n"
      "  var sum = 0\n"
      "  for e in m { sum += e.value }\n"
      "  got := unwrap_ok(ok(\"hello\"))\n"
      "  if got != null { sum += got.length().to_int() or 0 }\n"
      "  t := Tag(name: \"xyz\")\n"
      "  return sum + show(t)\n"
      "}\n",
      true);

  /* Case 17: interpolated value_text/to_string, default struct constructor arg, and place-returning match/map views. */
  run_hir_lower_case(
      "type Opts {\n"
      "  scale Int = 3\n"
      "  bias Int? = null\n"
      "}\n"
      "type Box { v Int }\n"
      "fn Box.to_string() String { return f\"B({self.v})\" }\n"
      "enum Slot {\n"
      "  Empty\n"
      "  Full(xs List[Int])\n"
      "}\n"
      "fn hold Slot.items() &List[Int]? {\n"
      "  return match self {\n"
      "    Full(xs) => xs\n"
      "    _ => null\n"
      "  }\n"
      "}\n"
      "fn apply(x Int, o &Opts = Opts()) Int { return x * o.scale + (o.bias or 0) }\n"
      "fn main() Int {\n"
      "  s := f\"{Box(7)} {1.5} {true}\"\n"
      "  sl := Slot.Full([10, 20, 30])\n"
      "  var total = apply(4) + (s.length().to_int() or 0)\n"
      "  xs := sl.items()\n"
      "  if xs != null { total += xs[1] }\n"
      "  m := {\"k\": 5}\n"
      "  v := m.get(\"k\")\n"
      "  if v != null { total += v }\n"
      "  return total\n"
      "}\n",
      true);

  /* Case 18: constant binary int expression folding and narrowed optional function callees. */
  run_hir_lower_case(
      "BASE_VAL := -50 - 1\n"
      "fn apply_opt(f &(fn(Int) Int)?, x Int) Int {\n"
      "  if f == null { return x }\n"
      "  return f(x)\n"
      "}\n"
      "fn main() Int {\n"
      "  return apply_opt(x => x + 10, BASE_VAL)\n"
      "}\n",
      true);

  /* Case 19: local resource with fallible close() inside a Result-returning function. */
  run_hir_lower_case(
      "type Handle {\n"
      "  fail Bool\n"
      "}\n"
      "fn move Handle.close() Void! {\n"
      "  if self.fail { return error(Error(\"close failed\")) }\n"
      "  return ok()\n"
      "}\n"
      "fn run_with(fail Bool) Int! {\n"
      "  h := Handle(fail)\n"
      "  _ := h.fail\n"
      "  return ok(42)\n"
      "}\n"
      "fn main() Int {\n"
      "  a := run_with(false)\n"
      "  b := run_with(true)\n"
      "  var out = 0\n"
      "  if v := a { out += v }\n"
      "  if b.is_error() { out += 1 }\n"
      "  return out\n"
      "}\n",
      true);

  /* Case 20: conditional partial field move drop flags and optional resource fields. */
  run_hir_lower_case(
      "type Tok { id Int }\n"
      "fn move Tok.close() Void! {\n"
      "  _ := self.id\n"
      "  return ok()\n"
      "}\n"
      "type Pair {\n"
      "  a Tok\n"
      "  b Tok?\n"
      "}\n"
      "fn take_opt(t Tok?) Void! {\n"
      "  _ := t != null\n"
      "  return ok()\n"
      "}\n"
      "fn pick(flag Bool) Tok! {\n"
      "  p := Pair(Tok(1), Tok(2))\n"
      "  if flag { take_opt(p.b)? }\n"
      "  return ok(p.a)\n"
      "}\n"
      "fn main() Int {\n"
      "  r := pick(true)\n"
      "  if t := r { return t.id }\n"
      "  return 0\n"
      "}\n",
      true);

  /* Case 21: SIMD splat/cmp/bitmask, Map for-loop iteration, and String.scalar_at. */
  run_hir_lower_case(
      "fn main() Int {\n"
      "  v := Simd[UInt8, 16](fill: 65)\n"
      "  w := Simd[UInt8, 16](fill: 65)\n"
      "  mask := (v == w).bitmask()\n"
      "  m := {\"a\": 10, \"b\": 20}\n"
      "  var sum = mask\n"
      "  for e in m { sum += e.value }\n"
      "  sum += \"ABC\".scalar_at(1)\n"
      "  return sum\n"
      "}\n",
      true);

  /* Case 22: escaping closure move capture, chained optional coalesce, var-& interface boxing, and dying Result.get(). */
  run_hir_lower_case(
      "interface Counter {\n"
      "  var fn bump(n Int) Int\n"
      "}\n"
      "type Acc {\n"
      "  total Int\n"
      "}\n"
      "fn var Acc.bump(n Int) Int {\n"
      "  self.total += n\n"
      "  return self.total\n"
      "}\n"
      "fn apply_var(var c &Counter, f fn(var &Counter) Int) Int {\n"
      "  return f(c)\n"
      "}\n"
      "fn make_getter(s &String) fn() String {\n"
      "  owned := s.clone()\n"
      "  return () => owned.clone()\n"
      "}\n"
      "fn make_res(n Int) String! {\n"
      "  return ok(f\"v{n}\")\n"
      "}\n"
      "fn pick_opt(a Int?, b Int?, c Int) Int {\n"
      "  return a or b or c\n"
      "}\n"
      "fn main() Int {\n"
      "  r := make_res(7)\n"
      "  s := r.get()\n"
      "  g := make_getter(s)\n"
      "  x := apply_var(Acc(10), (var c) => c.bump(5))\n"
      "  return x + pick_opt(null, 3, 9) + (g().length().to_int() or 0)\n"
      "}\n",
      true);

  /* Case 23: hold temp promotion, resource overwrite parking, partial field move with refill, and var place view alias. */
  run_hir_lower_case(
      "type Door {\n"
      "  id Int\n"
      "}\n"
      "fn move Door.close() Void! {\n"
      "  _ := self.id\n"
      "  return ok()\n"
      "}\n"
      "type Room {\n"
      "  a, b Door\n"
      "}\n"
      "type Box {\n"
      "  val Int\n"
      "}\n"
      "fn var hold Box.sure() &Int {\n"
      "  return self.val\n"
      "}\n"
      "fn main() Int {\n"
      "  var doors = [Door(1)]\n"
      "  found := doors.get_or(0, Door(2))\n"
      "  var room = Room(Door(3), Door(4))\n"
      "  room.a = Door(5)\n"
      "  room = Room(room.b, Door(6))\n"
      "  var bx = Box(10)\n"
      "  var v = bx.sure()\n"
      "  v += 5\n"
      "  return found.id + room.a.id + room.b.id + v + bx.val\n"
      "}\n",
      true);

  /* Case 24: unused/reordered generic type params (#8714) and MR_TAKES_DYING on Bytes.decode_utf8 (#8802). */
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    const MsSpan file = test_overlay_path(&arena, "hir_lower_8714_8802.ms");
    const char *src =
        "import BytesBuilder from \"@std/bytes.ms\"\n"
        "type Box { value Int }\n"
        "fn Box.tag[T]() Int => return self.value + 10\n"
        "fn size_of[T]() Int => return 8\n"
        "fn reversed[A, B](b B, a A) Int => return 42\n"
        "fn mk() String {\n"
        "  var out = BytesBuilder()\n"
        "  out.append(104)\n"
        "  return out.drain().decode_utf8() or \"\"\n"
        "}\n"
        "fn main() Int {\n"
        "  b := Box(5)\n"
        "  s := mk()\n"
        "  return size_of[Int]() + b.tag[String]() + reversed[String, Int](1, s)\n"
        "}\n";
    const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(src)};
    const MsOverlay overlay = {.files = &entry, .count = 1};
    const MsLoadOptions load_opts = {.overlay = &overlay};
    MsGraph graph = {0};
    ms_project_load(&arena, &names, file, &load_opts, &graph);
    CHECK(graph.diagnostic_count == 0);
    MsCheckProgram prog = {0};
    const MsCheckOptions chk_opts = {0};
    ms_check_graph_with(&prog, &names, &graph, &chk_opts);
    ms_hir_check(&prog);
    CHECK(prog.diagnostics.len == 0);
    MirModule mod = {0};
    mir_module_init(&mod);
    MsStrBuild err = ms_strbuild_new();
    CHECK(ms_lower_program(&prog, 0, &mod, &err));
    MirVerifyErrors verrs = {0};
    CHECK(mir_verify_module(&mod, false, &verrs));
    mir_verify_errors_free(&verrs);
    bool decode_takes_dying = false;
    for (size_t ei = 0; ei < mod.externs.len; ei++) {
      if (ms_span_is_text(ms_names_span(&mod.names, mod.externs.ptr[ei].name), "msrt_bytes_decode_utf8") &&
          mod.externs.ptr[ei].role == MR_TAKES_DYING) {
        decode_takes_dying = true;
      }
    }
    CHECK(decode_takes_dying);
    ms_strbuild_free(&err);
    mir_module_free(&mod);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* Case 25: non-Clonable drop() type boxed in an interface denies vtable clone without a dummy close(),
   * and a standard type defining both drop() and close() is rejected at lowering. */
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    const MsSpan file = test_overlay_path(&arena, "hir_lower_vtable_deny_clone.ms");
    const char *src =
        "import HashAlgorithm, Hasher from \"@std/crypto/crypto.ms\"\n"
        "fn main() Int {\n"
        "  var m = {\"a\": 1}\n"
        "  var h = HashAlgorithm.Sha256.hasher()\n"
        "  h.update(\"a\".to_bytes())\n"
        "  return (h.finish().length().to_int() or 0) + (m.get(\"a\") or 0)\n"
        "}\n";
    const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(src)};
    const MsOverlay overlay = {.files = &entry, .count = 1};
    const MsLoadOptions load_opts = {.overlay = &overlay};
    MsGraph graph = {0};
    ms_project_load(&arena, &names, file, &load_opts, &graph);
    CHECK(graph.diagnostic_count == 0);
    MsCheckProgram prog = {0};
    const MsCheckOptions chk_opts = {0};
    ms_check_graph_with(&prog, &names, &graph, &chk_opts);
    ms_hir_check(&prog);
    CHECK(prog.diagnostics.len == 0);
    MirModule mod = {0};
    mir_module_init(&mod);
    MsStrBuild err = ms_strbuild_new();
    CHECK(ms_lower_program(&prog, 0, &mod, &err));
    MirVerifyErrors verrs = {0};
    const bool verified = mir_verify_module(&mod, false, &verrs);
    if (!verified && verrs.errors.len > 0) {
      MsStrBuild msg = ms_strbuild_new();
      mir_verify_error_text(&verrs.errors.ptr[0], &msg);
      const MsSpan ms = ms_strbuild_span(&msg);
      (void)fprintf(stderr, "Case 25 mir_verify failed: %.*s\n", (int)ms.len, (const char *)ms.ptr);
      ms_strbuild_free(&msg);
    }
    CHECK(verified);
    mir_verify_errors_free(&verrs);
    bool found_hasher_vt = false;
    for (size_t vi = 0; vi < mod.vtables.len; vi++) {
      const MirVtable *vt = &mod.vtables.ptr[vi];
      const MsSpan vname = ms_names_span(&mod.names, vt->name);
      if (span_has(vname, "DigestHasher") && span_has(vname, "Hasher")) {
        found_hasher_vt = true;
        CHECK(vt->close_drop == 0);
        CHECK(vt->deny_clone);
      }
    }
    CHECK(found_hasher_vt);
    bool checked_drop_hook = false;
    for (size_t ti = 0; ti < mod.type_defs.len; ti++) {
      if (mod.type_defs.ptr[ti].drop_fn1 == 0) continue;
      checked_drop_hook = true;
      const MirFunc *df = &mod.funcs.ptr[mod.type_defs.ptr[ti].drop_fn1 - 1];
      for (size_t bi = 0; bi < df->blocks.len; bi++) {
        const MirBlockData *bb = &df->blocks.ptr[bi];
        for (size_t ii = 0; ii < bb->insts.len; ii++) {
          const MirInst *in = &bb->insts.ptr[ii];
          if (mir_call_ext(in) && in->imm.a < mod.externs.len) {
            CHECK(mod.externs.ptr[in->imm.a].role != MR_UNWINDING);
          }
        }
      }
    }
    CHECK(checked_drop_hook);
    ms_strbuild_free(&err);
    mir_module_free(&mod);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    const MsSpan file = test_overlay_path(&arena, "hir_lower_dual_drop_close.ms");
    const char *src =
        "type Dual { raw Int }\n"
        "fn move Dual.drop() Void { return }\n"
        "fn move Dual.close() Void! { return ok() }\n"
        "fn main() Void! {\n"
        "  _d := Dual(1)\n"
        "}\n";
    const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(src)};
    const MsOverlay overlay = {.files = &entry, .count = 1};
    const MsLoadOptions load_opts = {.overlay = &overlay};
    MsGraph graph = {0};
    ms_project_load(&arena, &names, file, &load_opts, &graph);
    CHECK(graph.diagnostic_count == 0);
    MsCheckProgram prog = {0};
    const MsCheckOptions chk_opts = {0};
    ms_check_graph_with(&prog, &names, &graph, &chk_opts);
    ms_hir_check(&prog);
    CHECK(prog.diagnostics.len == 0);
    prog.user_modules = 0;
    MirModule mod = {0};
    mir_module_init(&mod);
    MsStrBuild err = ms_strbuild_new();
    CHECK(!ms_lower_program(&prog, 0, &mod, &err));
    CHECK(span_has(ms_strbuild_span(&err), "cannot define both `drop` and `close`"));
    ms_strbuild_free(&err);
    mir_module_free(&mod);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }
  {
    /* Bytes([1, 2, 3]) and Bytes(xs) must drop their moved list arguments after copying into Bytes. */
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    const MsSpan file = test_overlay_path(&arena, "hir_lower_bytes_ctor_drop.ms");
    const char *src =
        "import Bytes from \"@std/bytes.ms\"\n"
        "fn main() Int {\n"
        "  a := Bytes([1, 2, 3])\n"
        "  xs List[UInt8] := [4, 5, 6]\n"
        "  b := Bytes(xs)\n"
        "  return (a.length() + b.length()).to_int() or 0\n"
        "}\n";
    const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(src)};
    const MsOverlay overlay = {.files = &entry, .count = 1};
    const MsLoadOptions load_opts = {.overlay = &overlay};
    MsGraph graph = {0};
    ms_project_load(&arena, &names, file, &load_opts, &graph);
    CHECK(graph.diagnostic_count == 0);
    MsCheckProgram prog = {0};
    const MsCheckOptions chk_opts = {0};
    ms_check_graph_with(&prog, &names, &graph, &chk_opts);
    ms_hir_check(&prog);
    CHECK(prog.diagnostics.len == 0);
    MirModule mod = {0};
    mir_module_init(&mod);
    MsStrBuild err = ms_strbuild_new();
    CHECK(ms_lower_program(&prog, 0, &mod, &err));
    MirVerifyErrors verrs = {0};
    CHECK(mir_verify_module(&mod, false, &verrs));
    mir_verify_errors_free(&verrs);
    /* Both `[1, 2, 3]` and `xs` are moved into Bytes(...); main must emit MOP_Drop for both lists. */
    uint32_t list_drops = 0;
    for (size_t fi = 0; fi < mod.funcs.len; fi++) {
      const MirFunc *fn = &mod.funcs.ptr[fi];
      if (!ms_span_is_text(ms_names_span(&mod.names, fn->name), "main")) continue;
      for (size_t bi = 0; bi < fn->blocks.len; bi++) {
        for (size_t ii = 0; ii < fn->blocks.ptr[bi].insts.len; ii++) {
          const MirInst *in = &fn->blocks.ptr[bi].insts.ptr[ii];
          if (in->op != MOP_Drop || in->nargs == 0) continue;
          const MirValue v = in->args[in->nargs > 1 ? 1u : 0u];
          if (v < fn->values.len && mir_ty_is_list(&mod, fn->values.ptr[v], NULL)) list_drops++;
        }
      }
    }
    CHECK(list_drops >= 2);
    ms_strbuild_free(&err);
    mir_module_free(&mod);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  return failures == 0 ? 0 : 1;
}
