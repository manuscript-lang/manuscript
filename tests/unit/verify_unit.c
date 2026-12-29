/* Unit tests for compiler/verify/: structural rules (MSV001-MSV006, MSV010), verify-mode lowering,
 * counted-loop lifting, and 30-op MIR -> Lean 4 emission. */
#include <stdio.h>
#include <string.h>

#include "base/arena.h"
#include "base/intern.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/hir/hir.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir.h"
#include "compiler/project/project.h"
#include "compiler/verify/verify.h"
#include "overlay_source.h"

static int failures = 0;

#define CHECK(cond)                                                                                  \
  do {                                                                                               \
    if (!(cond)) {                                                                                   \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                 \
      failures++;                                                                                    \
    }                                                                                                \
  } while (0)

static bool span_contains(MsSpan haystack, const char *needle) {
  size_t at = 0;
  return ms_span_find(haystack, ms_span_of_text(needle), &at);
}

static bool has_code(const MsVerifyResult *res, const char *code) {
  for (uint32_t i = 0; i < res->finding_count; i++) {
    if (res->findings[i].code != NULL && strcmp(res->findings[i].code, code) == 0) {
      return true;
    }
  }
  return false;
}

static void load_and_check(const char *source, MsArena *arena, MsNames *names, MsGraph *graph,
                           MsCheckProgram *prog) {
  const MsSpan file = test_overlay_path(arena, "verify_unit_case.ms");
  CHECK(file.len != 0);
  const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(source)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions load_opts = {.overlay = &overlay};
  ms_project_load(arena, names, file, &load_opts, graph);
  CHECK(graph->diagnostic_count == 0);
  const MsCheckOptions chk_opts = {0};
  ms_check_graph_with(prog, names, graph, &chk_opts);
  ms_hir_check(prog);
  CHECK(prog->diagnostics.len == 0);
}

static void test_valid_laws_loops_and_lean_emission(void) {
  static const char SRC[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "\n"
      "type Hold {\n"
      "  limit Int\n"
      "  used Int\n"
      "}\n"
      "\n"
      "fn Hold.invariant() Bool {\n"
      "  return self.limit >= 0 and self.used >= 0 and self.used <= self.limit\n"
      "}\n"
      "\n"
      "fn Hold.transition(next Hold) Bool {\n"
      "  return next.limit == self.limit and next.used >= self.used\n"
      "}\n"
      "\n"
      "fn new_hold(limit Int) Hold? {\n"
      "  if limit < 0 {\n"
      "    return null\n"
      "  }\n"
      "  return Hold(limit: limit, used: 0)\n"
      "}\n"
      "\n"
      "fn var Hold.take(amount Int) Bool {\n"
      "  if amount < 0 or amount > self.limit - self.used {\n"
      "    return false\n"
      "  }\n"
      "  self.used = self.used + amount\n"
      "  return true\n"
      "}\n"
      "\n"
      "fn sum_n(n Int) Int {\n"
      "  require(n >= 0 and n <= 1000)\n"
      "  var total = 0\n"
      "  for i in 0..n {\n"
      "    total = total + 1\n"
      "  }\n"
      "  return total\n"
      "}\n"
      "\n"
      "verify \"sum_n equals n\" {\n"
      "  n := given[Int]()\n"
      "  require(n >= 0 and n <= 1000)\n"
      "  prove(sum_n(n) == n)\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);

  MsStrBuild lean = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(span_contains(out, "import Manuscript"));
  CHECK(span_contains(out, "def module : MirModule"));
  CHECK(span_contains(out, "theorem verify_0_"));
  CHECK(span_contains(out, "theorem invariant_Hold_take_"));
  CHECK(span_contains(out, "theorem transition_Hold_take_"));
  CHECK(span_contains(out, "theorem constructor_Hold_new_hold_"));
  CHECK(span_contains(out, "theorem precondSafe_sum_n_"));
  CHECK(span_contains(out, "runLoop"));
  CHECK(span_contains(out, "def verifyReport : List VerifyEntry"));

  /* Verify blocks must not leak into normal compiled MIR lowering. */
  MirModule normal_mod = {0};
  mir_module_init(&normal_mod);
  MsStrBuild lerr = ms_strbuild_new();
  CHECK(ms_lower_program(&prog, 0, &normal_mod, &lerr));
  for (size_t i = 0; i < normal_mod.externs.len; i++) {
    const MsSpan ename = ms_names_span(&normal_mod.names, normal_mod.externs.ptr[i].name);
    CHECK(!ms_span_starts_with(ename, ms_span_of_text("msrt_verify_")));
  }
  ms_strbuild_free(&lerr);
  mir_module_free(&normal_mod);

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_structural_rule_diagnostics(void) {
  static const char SRC[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "\n"
      "type Guarded {\n"
      "  n Int\n"
      "}\n"
      "\n"
      "fn Guarded.invariant() Bool {\n"
      "  return self.n >= 0\n"
      "}\n"
      "\n"
      "fn bad_fn(var g &Guarded, x Int) Int {\n"
      "  g.n = -1\n"
      "  y := given[Int]()\n"
      "  prove(y == x)\n"
      "  z := x + 1\n"
      "  require(z > 0)\n"
      "  return z\n"
      "}\n"
      "\n"
      "fn raw_construct() Void {\n"
      "  g := Guarded(n: 5)\n"
      "  void g\n"
      "}\n"
      "\n"
      "extern fn impure_probe(x Int) Int\n"
      "\n"
      "verify \"bad symbolic\" {\n"
      "  f := given[fn() Void]()\n"
      "  void f\n"
      "  void impure_probe(1)\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(!ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(has_code(&rules, "MSV001"));
  CHECK(has_code(&rules, "MSV002"));
  CHECK(has_code(&rules, "MSV004"));
  CHECK(has_code(&rules, "MSV005"));
  CHECK(has_code(&rules, "MSV006"));
  CHECK(has_code(&rules, "MSV010"));

  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_malformed_law_signature(void) {
  static const char SRC[] =
      "type Bad {\n"
      "  x Int\n"
      "}\n"
      "\n"
      "fn Bad.invariant() Int {\n"
      "  return self.x\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(!ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(has_code(&rules, "MSV003"));

  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_nested_records_strings_and_loop_families(void) {
  static const char SRC[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "\n"
      "type Wallet {\n"
      "  owner String\n"
      "  bal Balance\n"
      "}\n"
      "\n"
      "type Balance {\n"
      "  available Int\n"
      "  held Int\n"
      "}\n"
      "\n"
      "fn Wallet.invariant() Bool {\n"
      "  return self.owner.length() > 0 and self.bal.available >= 0 and self.bal.held >= 0 and self.bal.available + self.bal.held <= 1000000\n"
      "}\n"
      "\n"
      "fn Wallet.transition(next Wallet) Bool {\n"
      "  return next.owner == self.owner and next.bal.available + next.bal.held == self.bal.available + self.bal.held\n"
      "}\n"
      "\n"
      "fn new_wallet(owner String, initial Int) Wallet? {\n"
      "  if owner.length() == 0 or initial < 0 or initial > 1000000 {\n"
      "    return null\n"
      "  }\n"
      "  return Wallet(owner: owner, bal: Balance(available: initial, held: 0))\n"
      "}\n"
      "\n"
      "fn var Wallet.reserve(amt Int) Bool {\n"
      "  if amt < 0 or amt > self.bal.available {\n"
      "    return false\n"
      "  }\n"
      "  self.bal.available = self.bal.available - amt\n"
      "  self.bal.held = self.bal.held + amt\n"
      "  return true\n"
      "}\n"
      "\n"
      "fn drain(budget, steps Int) Int {\n"
      "  require(steps >= 0 and steps <= 1000 and budget >= steps * 2 and budget <= 1000000)\n"
      "  var rem = budget\n"
      "  for i in 0..steps {\n"
      "    rem = rem - 2\n"
      "  }\n"
      "  return rem\n"
      "}\n"
      "\n"
      "fn countdown(start Int) Int {\n"
      "  require(start >= 0 and start <= 1000)\n"
      "  var i = start\n"
      "  var acc = 0\n"
      "  while i > 0 {\n"
      "    acc = acc + 3\n"
      "    i = i - 1\n"
      "  }\n"
      "  return acc\n"
      "}\n"
      "\n"
      "fn triangular(n Int) Int {\n"
      "  require(n >= 0 and n <= 1000)\n"
      "  var total = 0\n"
      "  for i in 0..n {\n"
      "    total = total + i\n"
      "  }\n"
      "  return total\n"
      "}\n"
      "\n"
      "verify \"string concat length\" {\n"
      "  a := given[String]()\n"
      "  b := given[String]()\n"
      "  require(a.length() <= 1000 and b.length() <= 1000)\n"
      "  c := a + b\n"
      "  prove(c.length() == a.length() + b.length())\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);

  MsStrBuild lean = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(span_contains(out, "set_option linter.unusedVariables false"));
  CHECK(span_contains(out, "List UInt8"));
  CHECK(span_contains(out, "theorem invariant_Wallet_reserve_"));
  CHECK(span_contains(out, "theorem transition_Wallet_reserve_"));
  CHECK(span_contains(out, "theorem constructor_Wallet_new_wallet_"));
  CHECK(span_contains(out, "theorem precondSafe_drain_"));
  CHECK(span_contains(out, "theorem precondSafe_countdown_"));
  CHECK(span_contains(out, "theorem precondSafe_triangular_"));
  CHECK(span_contains(out, "theorem verify_0_"));

  /* Topological type emission: inner Balance (f_0 : Int) must precede outer Wallet (f_0 : (List UInt8)). */
  size_t bal_pos = 0;
  size_t wal_pos = 0;
  CHECK(ms_span_find(out, ms_span_of_text("f_0 : Int"), &bal_pos));
  CHECK(ms_span_find(out, ms_span_of_text("f_0 : (List UInt8)"), &wal_pos));
  CHECK(bal_pos < wal_pos);

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_collections_set_map_list_bytes(void) {
  static const char SRC[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "import Bytes from \"@std/bytes.ms\"\n"
      "\n"
      "type Registry {\n"
      "  ids Set[Int]\n"
      "  max_size UInt\n"
      "}\n"
      "\n"
      "fn Registry.invariant() Bool {\n"
      "  return self.ids.length() <= self.max_size\n"
      "}\n"
      "\n"
      "fn new_registry(max_size UInt) Registry {\n"
      "  return Registry(ids: Set(), max_size: max_size)\n"
      "}\n"
      "\n"
      "fn var Registry.register(id Int) Bool {\n"
      "  if self.ids.contains(id) { return true }\n"
      "  if self.ids.length() >= self.max_size { return false }\n"
      "  self.ids.add(id)\n"
      "  return true\n"
      "}\n"
      "\n"
      "fn var Registry.unregister(id Int) Void {\n"
      "  self.ids.remove(id)\n"
      "}\n"
      "\n"
      "fn count_items(xs List[Int]) Int {\n"
      "  require(xs.length() <= 1000000)\n"
      "  var total = 0\n"
      "  for x in xs { total = total + 1 }\n"
      "  return total\n"
      "}\n"
      "\n"
      "fn safe_byte_at(b Bytes, i UInt) UInt8 {\n"
      "  if i < b.length() { return b.get(i) }\n"
      "  return 0\n"
      "}\n"
      "\n"
      "verify \"set map list bytes symbolic laws\" {\n"
      "  var s = given[Set[Int]]()\n"
      "  var m = given[Map[Int, Int]]()\n"
      "  var xs = given[List[Int]]()\n"
      "  a := given[Bytes]()\n"
      "  b := given[Bytes]()\n"
      "  k := given[Int]()\n"
      "  require(xs.length() <= 1000 and a.length() <= 1000 and b.length() <= 1000)\n"
      "  s.add(k)\n"
      "  prove(s.contains(k))\n"
      "  m.add(k, 42)\n"
      "  prove(m.contains(k))\n"
      "  n := xs.length()\n"
      "  xs.append(k)\n"
      "  prove(xs.length() == n + 1)\n"
      "  c := a.concat(b)\n"
      "  prove(c.length() == a.length() + b.length())\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);

  MsStrBuild lean = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(span_contains(out, "(MsSet Int)"));
  CHECK(span_contains(out, "(MsMap Int Int)"));
  CHECK(span_contains(out, "(List Int)"));
  CHECK(span_contains(out, "(List UInt8)"));
  CHECK(span_contains(out, "theorem invariant_Registry_register_"));
  CHECK(span_contains(out, "theorem invariant_Registry_unregister_"));
  CHECK(span_contains(out, "theorem constructor_Registry_new_registry_"));
  CHECK(span_contains(out, "theorem precondSafe_count_items_"));
  CHECK(span_contains(out, "theorem faultFree_safe_byte_at_"));
  CHECK(span_contains(out, "theorem verify_0_"));

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_soundness_and_edge_case_regressions(void) {
  /* 1. Float.ofBits, UInt64 >= 2^63, wrapping int conv, Result error payload, transitive faults,
   *    require-without-faults, non-invariant loop bound, generic given[Pair[Int]], factory method
   *    constructor theorem, and newline sanitization in verify block name. */
  static const char SRC_EMIT[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "\n"
      "type Pair[T] {\n"
      "  a T\n"
      "  b T\n"
      "}\n"
      "\n"
      "type Guarded {\n"
      "  n Int\n"
      "}\n"
      "\n"
      "fn Guarded.invariant() Bool {\n"
      "  return self.n >= 0\n"
      "}\n"
      "\n"
      "type Factory {\n"
      "  base Int\n"
      "}\n"
      "\n"
      "fn Factory.make_guarded(x Int) Guarded? {\n"
      "  if x < 0 { return null }\n"
      "  return Guarded(n: x)\n"
      "}\n"
      "\n"
      "fn float_consts() Float {\n"
      "  x := 0.0\n"
      "  y := 1.0\n"
      "  z := -0.0\n"
      "  return x + y + z\n"
      "}\n"
      "\n"
      "fn big_u64() UInt64 {\n"
      "  return 18446744073709551615\n"
      "}\n"
      "\n"
      "fn bad_u64_add() UInt64 {\n"
      "  x UInt64 := 18446744073709551615\n"
      "  return x + 1\n"
      "}\n"
      "\n"
      "fn wrap_i_to_u(x Int) UInt64 {\n"
      "  return x.to_uint64_wrapping()\n"
      "}\n"
      "\n"
      "fn div10(x Int) Int {\n"
      "  return 10 / x\n"
      "}\n"
      "\n"
      "fn calls_div10(x Int) Int {\n"
      "  return div10(x)\n"
      "}\n"
      "\n"
      "fn only_require(x Int) Int {\n"
      "  require(x > 0)\n"
      "  return x\n"
      "}\n"
      "\n"
      "fn shrink_loop(n Int) Int {\n"
      "  var i = 0\n"
      "  var j = n\n"
      "  while i < j {\n"
      "    i = i + 1\n"
      "    j = j - 1\n"
      "  }\n"
      "  return i\n"
      "}\n"
      "\n"
      "verify \"line1\\nline2\" {\n"
      "  p := given[Pair[Int]]()\n"
      "  prove(p.a == p.a)\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC_EMIT, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);

  MsStrBuild lean = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(span_contains(out, "(Float.ofBits 0)"));
  CHECK(span_contains(out, "(Float.ofBits 4607182418800017408)"));
  CHECK(span_contains(out, "(Float.ofBits 9223372036854775808)"));
  CHECK(span_contains(out, "18446744073709551615"));
  CHECK(!span_contains(out, "theorem faultFree_bad_u64_add_"));
  CHECK(span_contains(out, "MirTyKind.wrap .uint64"));
  CHECK(!span_contains(out, "theorem faultFree_calls_div10_"));
  CHECK(!span_contains(out, "theorem faultFree_only_require_"));
  CHECK(span_contains(out, "theorem precondSafe_only_require_"));
  CHECK(span_contains(out, "theorem constructor_Guarded_make_guarded_"));
  CHECK(span_contains(out, "verify \"line1 line2\"\n"));
  CHECK(!span_contains(out, "verify \"line1\nline2\""));
  CHECK(!span_contains(out, "(((p."));

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);

  /* 2. MSTD_RESULT error payload extraction must not lift an undefined `).get_1_0` projection. */
  static const char SRC_RESULT_ERR[] =
      "fn extract_err(r Int!) String {\n"
      "  return match r {\n"
      "    ok(_) => \"ok\"\n"
      "    error(e) => e.message\n"
      "  }\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena_res = ms_arena_new();
  MsNames names_res = {0};
  ms_names_init(&names_res);
  MsGraph graph_res = {0};
  MsCheckProgram prog_res = {0};
  load_and_check(SRC_RESULT_ERR, &arena_res, &names_res, &graph_res, &prog_res);

  MsStrBuild lean_res = ms_strbuild_new();
  MsStrBuild why_res = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog_res, 0, (MsSpan){0}, &lean_res, &why_res));
  const MsSpan out_res = ms_strbuild_span(&lean_res);
  CHECK(!span_contains(out_res, "theorem faultFree_extract_err_"));
  CHECK(!span_contains(out_res, ").get_1_0"));

  ms_strbuild_free(&lean_res);
  ms_strbuild_free(&why_res);
  ms_check_program_free(&prog_res);
  ms_names_free(&names_res);
  ms_arena_free(&arena_res);

  /* 3. Rule checks: plain transition reassignment MSV005, lambda escapes (MSV010 and MSV005). */
  static const char SRC_RULES[] =
      "type Counter {\n"
      "  n Int\n"
      "}\n"
      "\n"
      "fn Counter.invariant() Bool {\n"
      "  return self.n >= 0\n"
      "}\n"
      "\n"
      "fn Counter.transition(next Counter) Bool {\n"
      "  return next.n >= self.n\n"
      "}\n"
      "\n"
      "fn make_counter(n Int) Counter {\n"
      "  f := () => Counter(n: -1)\n"
      "  void f\n"
      "  return Counter(n: if n >= 0 { n } else { 0 })\n"
      "}\n"
      "\n"
      "fn var Counter.bad_cb() Void {\n"
      "  f := fn() Void {\n"
      "    var other = make_counter(1)\n"
      "    other.n = -1\n"
      "  }\n"
      "  void f\n"
      "}\n"
      "\n"
      "fn bypass_transition(a Counter) Void {\n"
      "  var c = make_counter(10)\n"
      "  c = a\n"
      "  void c\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena2 = ms_arena_new();
  MsNames names2 = {0};
  ms_names_init(&names2);
  MsGraph graph2 = {0};
  MsCheckProgram prog2 = {0};
  load_and_check(SRC_RULES, &arena2, &names2, &graph2, &prog2);

  MsVerifyResult rules2 = {0};
  CHECK(!ms_verify_check_rules(&prog2, &arena2, &rules2));
  uint32_t msv005_count = 0;
  uint32_t msv010_count = 0;
  for (uint32_t i = 0; i < rules2.finding_count; i++) {
    if (rules2.findings[i].code != NULL && strcmp(rules2.findings[i].code, "MSV005") == 0) msv005_count++;
    if (rules2.findings[i].code != NULL && strcmp(rules2.findings[i].code, "MSV010") == 0) msv010_count++;
  }
  CHECK(msv005_count == 2);
  CHECK(msv010_count == 1);

  ms_check_program_free(&prog2);
  ms_names_free(&names2);
  ms_arena_free(&arena2);
}

static void test_closures_interfaces_and_rich_loops(void) {
  static const char SRC[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "\n"
      "fn apply_twice(f fn(Int) Int, x Int) Int {\n"
      "  return f(f(x))\n"
      "}\n"
      "\n"
      "fn add_twice_k(k Int, x Int) Int {\n"
      "  require(k >= -1000000 and k <= 1000000 and x >= -1000000 and x <= 1000000)\n"
      "  add_k := fn(a Int) Int { return a + k }\n"
      "  return apply_twice(add_k, x)\n"
      "}\n"
      "\n"
      "fn local_pure_closure(x Int) Int {\n"
      "  id := fn(a Int) Int { return a }\n"
      "  return id(x)\n"
      "}\n"
      "\n"
      "interface Pricing {\n"
      "  fn price(qty Int) Int\n"
      "}\n"
      "\n"
      "type FlatPrice { base Int }\n"
      "type DiscountPrice { base Int\n  discount Int }\n"
      "\n"
      "fn FlatPrice.price(qty Int) Int {\n"
      "  require(qty >= 0 and qty <= 1000)\n"
      "  if self.base < 0 or self.base > 1000000 { return 0 }\n"
      "  return self.base * qty\n"
      "}\n"
      "\n"
      "fn DiscountPrice.price(qty Int) Int {\n"
      "  require(qty >= 0 and qty <= 1000)\n"
      "  if self.base < 0 or self.base > 1000000 or self.discount < 0 or self.discount >= self.base { return 0 }\n"
      "  return (self.base - self.discount) * qty\n"
      "}\n"
      "\n"
      "fn total_price(p Pricing, qty Int) Int {\n"
      "  require(qty >= 0 and qty <= 1000)\n"
      "  return p.price(qty)\n"
      "}\n"
      "\n"
      "fn use_flat(b Int, q Int) Int {\n"
      "  require(b >= 0 and b <= 1000000 and q >= 0 and q <= 1000)\n"
      "  p Pricing := FlatPrice(base: b)\n"
      "  return p.price(q)\n"
      "}\n"
      "\n"
      "fn use_discount(b Int, d Int, q Int) Int {\n"
      "  require(b >= 0 and b <= 1000000 and d >= 0 and d <= 1000000 and q >= 0 and q <= 1000)\n"
      "  p Pricing := DiscountPrice(base: b, discount: d)\n"
      "  return p.price(q)\n"
      "}\n"
      "\n"
      "fn step_up_two(n Int) Int {\n"
      "  require(n >= 0 and n <= 1000000)\n"
      "  var i = 0\n"
      "  var c = 0\n"
      "  while i < n {\n"
      "    c = c + 1\n"
      "    i = i + 2\n"
      "  }\n"
      "  return c\n"
      "}\n"
      "\n"
      "fn two_acc(n Int) Int {\n"
      "  require(n >= 0 and n <= 1000000)\n"
      "  var a = 0\n"
      "  var b = 0\n"
      "  for i in 0..n {\n"
      "    a = a + 1\n"
      "    b = b + 3\n"
      "  }\n"
      "  return a + b\n"
      "}\n"
      "\n"
      "fn contains_val(xs List[Int], target Int) Bool {\n"
      "  require(xs.length() <= 1000000)\n"
      "  for x in xs {\n"
      "    if x == target { return true }\n"
      "  }\n"
      "  return false\n"
      "}\n"
      "\n"
      "fn find_val(xs List[Int], target Int) UInt? {\n"
      "  require(xs.length() <= 1000000)\n"
      "  var i UInt = 0\n"
      "  while i < xs.length() {\n"
      "    if xs[i] == target { return i }\n"
      "    i = i + 1\n"
      "  }\n"
      "  return null\n"
      "}\n"
      "\n"
      "verify \"closures interfaces and rich loops\" {\n"
      "  k := given[Int]()\n"
      "  x := given[Int]()\n"
      "  p := given[Pricing]()\n"
      "  n := given[Int]()\n"
      "  xs := given[List[Int]]()\n"
      "  require(k >= -1000 and k <= 1000 and x >= -1000 and x <= 1000)\n"
      "  require(n >= 0 and n <= 1000 and xs.length() <= 1000)\n"
      "  prove(add_twice_k(k, x) == x + 2 * k)\n"
      "  prove(total_price(p, n) >= 0)\n"
      "  prove(two_acc(n) == 4 * n)\n"
      "  prove(contains_val(xs.clone(), x) == xs.contains(x))\n"
      "}\n"
      "\n"
      "fn main() Void { return }\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);

  MsStrBuild lean = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);

  /* Closed-world interface inductive with both concrete implementations and dispatcher. */
  CHECK(span_contains(out, "inductive MsIface_0 where"));
  CHECK(span_contains(out, "| v_0 (f_0 : "));
  CHECK(span_contains(out, "| v_1 (f_0 : "));
  CHECK(span_contains(out, "@[simp] def ms_iface_0_m_0"));

  /* Closures, early-exit loops (runLoopBreak), and multi-accumulator loops. */
  CHECK(span_contains(out, "(Int → Except String Int)"));
  CHECK(span_contains(out, "runLoopBreak"));
  CHECK(span_contains(out, "theorem precondSafe_add_twice_k_"));
  CHECK(span_contains(out, "theorem precondSafe_total_price_"));
  CHECK(span_contains(out, "theorem precondSafe_step_up_two_"));
  CHECK(span_contains(out, "theorem precondSafe_two_acc_"));
  CHECK(span_contains(out, "theorem precondSafe_contains_val_"));
  CHECK(span_contains(out, "theorem precondSafe_find_val_"));
  CHECK(span_contains(out, "theorem verify_0_"));

  /* Static devirtualization: local pure closure is proven fault-free, while higher-order param stays unverified. */
  CHECK(span_contains(out, "name := \"local_pure_closure\""));
  CHECK(span_contains(out, "theorem faultFree_local_pure_closure_"));
  CHECK(!span_contains(out, "theorem faultFree_apply_twice_"));

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_nested_mutating_loops_and_remaining_ops(void) {
  static const char SRC[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "\n"
      "type Counter {\n"
      "  count Int\n"
      "}\n"
      "\n"
      "fn Counter.invariant() Bool {\n"
      "  return self.count >= 0 and self.count <= 1000000\n"
      "}\n"
      "\n"
      "fn Counter.transition(next Counter) Bool {\n"
      "  return next.count >= self.count\n"
      "}\n"
      "\n"
      "fn new_counter(init Int) Counter? {\n"
      "  if init < 0 or init > 1000000 { return null }\n"
      "  return Counter(count: init)\n"
      "}\n"
      "\n"
      "fn var Counter.add_steps(n Int) Void {\n"
      "  require(n >= 0 and n <= 1000000 - self.count)\n"
      "  for i in 0..n {\n"
      "    self.count = self.count + 1\n"
      "  }\n"
      "}\n"
      "\n"
      "fn nested_grid_sum(n Int, m Int) Int {\n"
      "  var total = 0\n"
      "  for i in 0..n {\n"
      "    for j in 0..m {\n"
      "      total = total + 1\n"
      "    }\n"
      "  }\n"
      "  return total\n"
      "}\n"
      "\n"
      "fn copy_list(xs List[Int]) List[Int] {\n"
      "  var out List[Int] = []\n"
      "  for x in xs {\n"
      "    out.append(x)\n"
      "  }\n"
      "  return out\n"
      "}\n"
      "\n"
      "fn collect_set(xs List[Int]) Set[Int] {\n"
      "  var s = Set[Int]()\n"
      "  for x in xs {\n"
      "    s.add(x)\n"
      "  }\n"
      "  return s\n"
      "}\n"
      "\n"
      "fn narrow_to_u8(x Int) UInt8? {\n"
      "  return x.to_uint8()\n"
      "}\n"
      "\n"
      "verify \"nested, mutating, and narrowing\" {\n"
      "  n := given[Int]()\n"
      "  m := given[Int]()\n"
      "  xs := given[List[Int]]()\n"
      "  x := given[Int]()\n"
      "  require(n >= 0 and n <= 100 and m >= 0 and m <= 100 and x >= 0 and x <= 255)\n"
      "  prove(nested_grid_sum(n, m) == n * m)\n"
      "  len := xs.length()\n"
      "  out := copy_list(xs.clone())\n"
      "  s := collect_set(xs)\n"
      "  prove(out.length() == len and s.length() <= len)\n"
      "  prove(narrow_to_u8(x) != null)\n"
      "}\n"
      "\n"
      "fn main() Void { return }\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);

  MsStrBuild lean = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);

  /* Field-setter abbrev, lawOk invariant/transition, nested loop lp_1, collection slot promotion, narrowOpt. */
  CHECK(span_contains(out, "abbrev MsRec_"));
  CHECK(span_contains(out, "lawOk (ms_fn_"));
  CHECK(span_contains(out, "theorem invariant_Counter_add_steps_"));
  CHECK(span_contains(out, "theorem transition_Counter_add_steps_"));
  CHECK(span_contains(out, "fun lp_1 :"));
  CHECK(span_contains(out, "MirTyKind.inRangeBool .uint8"));
  CHECK(span_contains(out, "theorem verify_0_"));

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_verify_soundness_hardening(void) {
  static const char SRC[] =
      "import panic from \"@std/core.ms\"\n"
      "import Bytes from \"@std/bytes.ms\"\n"
      "import wrapping_add, wrapping_subtract, wrapping_multiply from \"@std/math/bits.ms\"\n"
      "import given, prove from \"@std/test/verify.ms\"\n"
      "type Vault { n Int }\n"
      "fn Vault.invariant() Bool { return self.n >= 0 }\n"
      "fn var Vault.bad_mut() Void { panic(\"boom\") }\n"
      "fn shl_i8(x Int8) Int8 { return x << 1 }\n"
      "fn wrap_i(x Int) Int { return wrapping_add(x, 1) }\n"
      "fn calls_panic() Void { panic(\"boom\") }\n"
      "fn calls_remove(var xs &List[Int]) Void { xs.remove(0) }\n"
      "fn unsafe_byte(b Bytes, i UInt) UInt8 { return b.get(i) }\n"
      "fn stuck_loop(n Int) Int {\n var i = n\n while i >= 0 { i = i }\n return i\n}\n"
      "fn wrong_dir_loop(n Int) Int {\n var i = 0\n while i < n { i = i - 1 }\n return i\n}\n"
      "fn growing_bound(var xs &List[Int]) UInt {\n var i UInt = 0\n while i < xs.length() {\n  xs.append(1)\n  i = i + 1\n }\n return i\n}\n"
      "fn wrap_ops(a, b Int) Int { return wrapping_multiply(wrapping_subtract(wrapping_add(a, b), 1), 2) }\n"
      "fn wrap_loop(n Int) Int {\n var i = 0\n while i < n { i = wrapping_add(i, 1) }\n return i\n}\n"
      "fn clear_second(x Int, var xs &List[Int]) Void { void x\n xs.clear() }\n"
      "fn mut_var_coll_idx(var xs &List[Int], i UInt) Int {\n n := xs.length()\n clear_second(0, xs)\n if i < n { return xs[i] }\n return 0\n}\n"
      "fn mut_bound_slot() Int {\n var n = 10\n var i = 0\n while i < n { n = n + 1\n i = i + 1 }\n return i\n}\n"
      "verify \"typed clear\" {\n"
      "  var xs = given[List[Int]]()\n  var s = given[Set[Int]]()\n  var m = given[Map[Int, Int]]()\n  xs.clear()\n  s.clear()\n  m.clear()\n"
      "  prove(xs.is_empty() and s.is_empty() and m.is_empty())\n"
      "}\n"
      "verify \"unliftable verify\" {\n  panic(\"x\")\n  prove(false)\n}\n"
      "fn main() Void { return }\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new(), rep = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(span_contains(out, "-- @ms-verify-unverified ") && span_contains(out, "verify \"unliftable verify\""));
  CHECK(span_contains(out, "invariant bad_mut"));
  CHECK(span_contains(out, "MirTyKind.wrap .int ("));
  MsVerifyResult run_res = {0};
  CHECK(!ms_verify_run_lean(&prog, 0, (MsSpan){0}, &arena, &run_res, &rep, &why));
  CHECK(has_code(&run_res, "MSV008") && run_res.finding_count >= 2);
  CHECK(!span_contains(out, "MirTyKind.ofU64 .int8 (MirTyKind.toU64") && span_contains(out, "MirTyKind.ofU64 .int (MirTyKind.toU64"));
  CHECK(!span_contains(out, "theorem faultFree_calls_panic_") && !span_contains(out, "theorem faultFree_calls_remove_"));
  CHECK(!span_contains(out, "theorem faultFree_unsafe_byte_") && !span_contains(out, "theorem faultFree_stuck_loop_"));
  CHECK(!span_contains(out, "theorem faultFree_wrong_dir_loop_") && !span_contains(out, "theorem faultFree_growing_bound_"));
  CHECK(!span_contains(out, "theorem faultFree_wrap_loop_") && !span_contains(out, "theorem faultFree_mut_var_coll_idx_"));
  CHECK(!span_contains(out, "theorem faultFree_mut_bound_slot_") && span_contains(out, "MirTyKind.wrap .int ("));
  CHECK(!span_contains(out, "status := VerifyStatus.assumed, detail := \"counted loop"));
  CHECK(!span_contains(out, "name := \"calls_panic\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 10, status := VerifyStatus.assumed"));
  CHECK(span_contains(out, "([] : (List Int))") && span_contains(out, "(MsSet.empty : (MsSet Int))") &&
        span_contains(out, "(MsMap.empty : (MsMap Int Int))"));

  ms_strbuild_free(&rep);
  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_impure_clone_and_typed_const_view(void) {
  static const char SRC[] =
      "import panic from \"@std/core.ms\"\n"
      "\n"
      "type BadClone {\n"
      "  n Int\n"
      "}\n"
      "\n"
      "fn BadClone.clone() BadClone {\n"
      "  if self.n < 0 { panic(\"bad clone\") }\n"
      "  return BadClone(n: self.n + 1)\n"
      "}\n"
      "\n"
      "fn uses_bad_clone(x BadClone) Int {\n"
      "  y := x.clone()\n"
      "  return y.n\n"
      "}\n"
      "\n"
      "TAGS := [\"a\", \"b\"]\n"
      "\n"
      "fn tag_count() UInt64 {\n"
      "  return TAGS.length()\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(!span_contains(out, "theorem faultFree_uses_bad_clone_"));
  CHECK(!span_contains(out, "theorem faultFree_BadClone_clone_"));
  CHECK(span_contains(out, ".const (.constView [.str [97], .str [98]])"));

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_iface_view_lifting_after_mutation(void) {
  static const char SRC[] =
      "import prove from \"@std/test/verify.ms\"\n"
      "\n"
      "interface Reader {\n"
      "  fn get() Int\n"
      "}\n"
      "\n"
      "type Counter {\n"
      "  x Int\n"
      "}\n"
      "\n"
      "fn Counter.get() Int {\n"
      "  return self.x\n"
      "}\n"
      "\n"
      "fn read_iface(r &Reader) Int {\n"
      "  return r.get()\n"
      "}\n"
      "\n"
      "fn var Counter.step() Int {\n"
      "  self.x = 42\n"
      "  return read_iface(self)\n"
      "}\n"
      "\n"
      "verify \"var iface view\" {\n"
      "  var c = Counter(x: 5)\n"
      "  prove(read_iface(c) == 5)\n"
      "  prove(c.step() == 42)\n"
      "}\n"
      "\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC, &arena, &names, &graph, &prog);

  MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(span_contains(out, ".ifaceNew (.borrow "));
  CHECK(!span_contains(out, ".v_0 (())"));
  CHECK(!span_contains(out, ".v_0 (p_0)"));

  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_round27_verify_encapsulation_and_defaults(void) {
  /* 4A: var param on field, mutating method on field, if-var alias, and generic swap on transition type. */
  static const char SRC_VAR_FIELD[] =
      "type Pos {\n"
      "  n Int\n"
      "  items List[Int]\n"
      "  opt Int?\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn clobber(var x &Int) Void {\n"
      "  x = -1\n"
      "}\n"
      "fn bad_var_arg(var p &Pos) Void {\n"
      "  clobber(p.n)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  static const char SRC_MUT_FIELD_RECV[] =
      "type Pos {\n"
      "  n Int\n"
      "  items List[Int]\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0 and self.items.length() > 0\n"
      "}\n"
      "fn bad_field_mut(var p &Pos) Void {\n"
      "  p.items.append(1)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  static const char SRC_IF_VAR_ALIAS[] =
      "type Pos {\n"
      "  items List[Int]\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.items.length() > 0\n"
      "}\n"
      "fn bad_if_var(var p &Pos) Void {\n"
      "  if var v = p.items[0]? {\n"
      "    v = -1\n"
      "  }\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  static const char SRC_IF_VAR_MAP_GET[] =
      "type Pos {\n"
      "  m Map[String, Int]\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return true\n"
      "}\n"
      "fn bad_if_var_get(var p &Pos) Void {\n"
      "  if var v = p.m.get(\"a\") {\n"
      "    v = -1\n"
      "  }\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  /* 4B: field default and param default forging invariant type. */
  static const char SRC_TYPE_DEFAULT[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "type BadWrap {\n"
      "  p Pos = Pos(n: -1)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  static const char SRC_PARAM_DEFAULT[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn bad_def(p Pos = Pos(n: -1)) Void {\n"
      "  void p\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  /* 4C: generic constructor, generic mutator, and non-constructor method forging Pos. */
  static const char SRC_GEN_CTOR[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn make_gen[U](u U) Pos {\n"
      "  void u\n"
      "  return Pos(n: -1)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  static const char SRC_GEN_MUT[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn var Pos.bad_gen[U](u U) Void {\n"
      "  void u\n"
      "  self.n = -1\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  static const char SRC_NON_CTOR_METHOD[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "type Box {\n"
      "  p Pos\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn Pos.forge() Box {\n"
      "  return Box(p: Pos(n: -1))\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  const struct {
    const char *src;
    const char *code;
  } cases[] = {
      {SRC_VAR_FIELD, "MSV005"},
      {SRC_MUT_FIELD_RECV, "MSV005"},
      {SRC_IF_VAR_ALIAS, "MSV005"},
      {SRC_IF_VAR_MAP_GET, "MSV005"},
      {SRC_TYPE_DEFAULT, "MSV010"},
      {SRC_PARAM_DEFAULT, "MSV010"},
      {SRC_GEN_CTOR, "MSV010"},
      {SRC_GEN_MUT, "MSV005"},
      {SRC_NON_CTOR_METHOD, "MSV010"},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(cases[i].src, &arena, &names, &graph, &prog);
    MsVerifyResult rules = {0};
    CHECK(!ms_verify_check_rules(&prog, &arena, &rules));
    CHECK(has_code(&rules, cases[i].code));
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 4C positive: mutating method returning Pos / Pos? emits well-typed Lean 4 constructor theorems. */
  static const char SRC_MUT_FACTORY[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn var Pos.bump_and_make() Pos {\n"
      "  self.n = self.n + 1\n"
      "  return Pos(n: self.n)\n"
      "}\n"
      "fn var Pos.bump_and_try() Pos? {\n"
      "  self.n = self.n + 1\n"
      "  return Pos(n: self.n)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC_MUT_FACTORY, &arena, &names, &graph, &prog);
  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);
  MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
  CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
  const MsSpan out = ms_strbuild_span(&lean);
  CHECK(span_contains(out, "theorem invariant_Pos_bump_and_make_"));
  CHECK(span_contains(out, "theorem constructor_Pos_bump_and_make_"));
  CHECK(span_contains(out, "theorem constructor_Pos_bump_and_try_"));
  CHECK(!span_contains(out, "(p_0 : Unit)"));
  CHECK(span_contains(out, "(hInv_0 : ms_fn_"));
  CHECK(span_contains(out, "| .ok (_, v) => ms_fn_"));
  CHECK(span_contains(out, "| .ok (_, .c_1 v) => ms_fn_"));
  ms_strbuild_free(&lean);
  ms_strbuild_free(&why);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_round28_verify_soundness(void) {
  /* 4A: MSV010 smuggling via var out-parameter in constructor function. */
  static const char SRC_SMUGGLE[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn smuggle(var out &List[Pos]) Pos {\n"
      "  out.append(Pos(n: -1))\n"
      "  return Pos(n: 1)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  /* 4B: Indirect function-value call bypassing MSV005 transition(next). */
  static const char SRC_INDIRECT_TR[] =
      "type Mono {\n"
      "  n Int\n"
      "}\n"
      "fn Mono.transition(next Mono) Bool {\n"
      "  return next.n >= self.n\n"
      "}\n"
      "fn call_cb(var m &Mono, f fn(var &Mono, Mono) Void, bad Mono) Void {\n"
      "  f(m, bad)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  /* 4B2: Generic impl method bypassing MSV005 transition(next). */
  static const char SRC_GEN_IMPL_TR[] =
      "type Mono {\n"
      "  n Int\n"
      "}\n"
      "fn Mono.transition(next Mono) Bool {\n"
      "  return next.n >= self.n\n"
      "}\n"
      "type Box[T] {\n"
      "  val T\n"
      "}\n"
      "fn Box[T].replace(var dst &T, src T) Void {\n"
      "  dst = src\n"
      "}\n"
      "fn bypass(var m &Mono, b Box[Mono], bad Mono) Void {\n"
      "  b.replace(m, bad)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  /* 4C: Chained if-var method call bypassing MSV005 encapsulation. */
  static const char SRC_CHAINED_IF_VAR[] =
      "type Pos {\n"
      "  nested Map[String, Map[String, Int]]\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return true\n"
      "}\n"
      "fn bad_chained(var p &Pos) Void? {\n"
      "  if var v = p.nested.get(\"a\")?.get(\"b\") {\n"
      "    v = -1\n"
      "  }\n"
      "  return void\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";

  const struct {
    const char *src;
    const char *code;
  } bad_cases[] = {
      {SRC_SMUGGLE, "MSV010"},
      {SRC_INDIRECT_TR, "MSV005"},
      {SRC_GEN_IMPL_TR, "MSV005"},
      {SRC_CHAINED_IF_VAR, "MSV005"},
  };
  for (size_t i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(bad_cases[i].src, &arena, &names, &graph, &prog);
    MsVerifyResult rules = {0};
    CHECK(!ms_verify_check_rules(&prog, &arena, &rules));
    CHECK(has_code(&rules, bad_cases[i].code));
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 4A positive: direct return inside if/match and ok(...) remain valid constructors. */
  static const char SRC_VALID_CTORS[] =
      "type Pos {\n"
      "  n Int\n"
      "}\n"
      "fn Pos.invariant() Bool {\n"
      "  return self.n > 0\n"
      "}\n"
      "fn make_branch(x Int) Pos {\n"
      "  return if x > 0 { Pos(n: x) } else { Pos(n: 1) }\n"
      "}\n"
      "fn make_res(x Int) Pos! {\n"
      "  if x <= 0 { return error(Error(message: \"bad\")) }\n"
      "  return ok(Pos(n: x))\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  MsGraph graph = {0};
  MsCheckProgram prog = {0};
  load_and_check(SRC_VALID_CTORS, &arena, &names, &graph, &prog);
  MsVerifyResult rules = {0};
  CHECK(ms_verify_check_rules(&prog, &arena, &rules));
  CHECK(rules.finding_count == 0);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_audit_coll_soundness_and_lifting(void) {
  /* 1. Map.get (.read wrapper), Map.add_default, List.set, verifyReport trust, and @ms-verify-site placement. */
  static const char SRC_COLL[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "fn map_lookup(m Map[Int, Int], k Int) Int? {\n"
      "  return m.get(k)\n"
      "}\n"
      "verify \"map get and list set\" {\n"
      "  var m = Map[Int, Int]()\n"
      "  k := given[Int]()\n"
      "  v := given[Int]()\n"
      "  m.add(k, v)\n"
      "  r := m.get(k)\n"
      "  prove(r != null)\n"
      "  m.add_default(k, 0)\n"
      "  prove(m.contains(k))\n"
      "  var xs = [10, 20, 30]\n"
      "  xs[1] = 99\n"
      "  prove(xs.length() == 3)\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_COLL, &arena, &names, &graph, &prog);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, "theorem verify_0_map_get_and_list_set"));
    CHECK(span_contains(out, "MsMap.get?"));
    CHECK(span_contains(out, "MsMap.addDefault"));
    CHECK(span_contains(out, ".set (v_"));
    CHECK(span_contains(out, "theorem faultFree_map_lookup_"));
    CHECK(span_contains(out, "{ name := \"map_lookup\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 3, "
                             "status := VerifyStatus.assumed"));
    /* @ms-verify-site must precede def ms_verify_0 so elaboration errors map to the right block. */
    size_t site_pos = 0, def_pos = 0;
    CHECK(ms_span_find(out, ms_span_of_text("-- @ms-verify-site verify_unit_case.ms:5 verify \"map get and list set\""), &site_pos));
    CHECK(ms_span_find(out, ms_span_of_text("@[simp] def ms_verify_0"), &def_pos));
    CHECK(site_pos < def_pos);
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 2. CustomKey with user equals/hash must NOT be abstracted to structural MsSet/MsMap. */
  static const char SRC_CUSTOM_EQ[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "type CustomKey {\n"
      "  id Int\n"
      "  tag Int\n"
      "}\n"
      "fn CustomKey.equals(other &CustomKey) Bool {\n"
      "  return self.id == other.id\n"
      "}\n"
      "fn CustomKey.hash() Int {\n"
      "  return self.id.hash()\n"
      "}\n"
      "verify \"custom equals\" {\n"
      "  var s = Set[CustomKey]()\n"
      "  s.add(CustomKey(id: 1, tag: 10))\n"
      "  prove(not s.contains(CustomKey(id: 1, tag: 20)))\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_CUSTOM_EQ, &arena, &names, &graph, &prog);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, "-- @ms-verify-unverified verify_unit_case.ms:12 verify \"custom equals\""));
    CHECK(!span_contains(out, "theorem verify_0_custom_equals"));
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 3. List[BadClone].clone() invoking user panic must be reported unverified, not assumed/proven. */
  static const char SRC_BAD_CLONE[] =
      "import panic from \"@std/core.ms\"\n"
      "type BadClone {\n"
      "  x Int\n"
      "}\n"
      "fn BadClone.clone() BadClone {\n"
      "  if self.x < 0 { panic(\"bad\") }\n"
      "  return BadClone(x: self.x)\n"
      "}\n"
      "fn clone_bad_list(xs List[BadClone]) List[BadClone] {\n"
      "  return xs.clone()\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_BAD_CLONE, &arena, &names, &graph, &prog);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, "{ name := \"clone_bad_list\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 10, "
                             "status := VerifyStatus.unverified"));
    CHECK(!span_contains(out, "theorem faultFree_clone_bad_list_"));
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 4. Law theorems calling helper functions must unfold helper ms_fn_* definitions. */
  static const char SRC_LAW_HELPER[] =
      "import require from \"@std/test/verify.ms\"\n"
      "fn valid_pair(a Int, b Int) Bool {\n"
      "  return a >= 0 and a <= b\n"
      "}\n"
      "type Span {\n"
      "  lo Int\n"
      "  hi Int\n"
      "}\n"
      "fn Span.invariant() Bool {\n"
      "  return valid_pair(self.lo, self.hi)\n"
      "}\n"
      "fn make_span(lo Int, hi Int) Span {\n"
      "  require(lo >= 0 and lo <= hi)\n"
      "  return Span(lo: lo, hi: hi)\n"
      "}\n"
      "fn var Span.bump(d Int) Void {\n"
      "  require(d >= 0 and d <= self.hi - self.lo)\n"
      "  self.lo = self.lo + d\n"
      "}\n"
      "fn main() Void {\n"
      "  return\n"
      "}\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_LAW_HELPER, &arena, &names, &graph, &prog);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, "theorem invariant_Span_bump_"));
    CHECK(span_contains(out, "theorem constructor_Span_make_span_"));
    /* Both invariant and constructor proofs must unfold ms_fn_0 (valid_pair). */
    size_t inv_pos = 0;
    CHECK(ms_span_find(out, ms_span_of_text("theorem invariant_Span_bump_"), &inv_pos));
    const MsSpan inv_tail = ms_span_of(out.ptr + inv_pos, out.len - inv_pos);
    CHECK(span_contains(inv_tail, "ms_fn_0"));
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }
}

static void test_audit_wave2_soundness_and_invariants(void) {
  /* 1. MsAlt.inRange, List/Set/Map Valid + element ranges, list elem field/iface lifting, nested mut field calls. */
  static const char SRC_INVARIANTS[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "interface Val { fn get() Int }\n"
      "type Box { n Int }\n"
      "fn Box.get() Int { return self.n }\n"
      "fn read_val(v Val) Int { return v.get() }\n"
      "type Inner { x Int }\n"
      "fn var Inner.inc() Void {\n"
      "  require(self.x < 100)\n"
      "  self.x = self.x + 1\n"
      "}\n"
      "type Outer { inner Inner }\n"
      "type Pos { n Int }\n"
      "fn Pos.invariant() Bool { return self.n > 0 }\n"
      "fn make_pos(n Int) Pos? {\n"
      "  if n <= 0 { return null }\n"
      "  return Pos(n: n)\n"
      "}\n"
      "fn var Pos.add_pos(other Pos) Void {\n"
      "  if self.n <= 1000 and other.n <= 1000 { self.n = self.n + other.n }\n"
      "}\n"
      "verify \"wave2 invariants\" {\n"
      "  opt := given[UInt8?]()\n"
      "  if opt != null { prove(opt.to_int() <= 255) }\n"
      "  var s = given[Set[Int]]()\n"
      "  var m = given[Map[Int, UInt8]]()\n"
      "  k := given[Int]()\n"
      "  if s.contains(k) { s.remove(k) }\n"
      "  if m.contains(k) { m.remove(k) }\n"
      "  var xs = given[List[Box]]()\n"
      "  require(xs.length() > 0)\n"
      "  xs[0].n = 7\n"
      "  prove(read_val(xs[0]) == 7)\n"
      "  var o = Outer(inner: Inner(x: 5))\n"
      "  o.inner.inc()\n"
      "  prove(o.inner.x == 6)\n"
      "  p := given[Pos]()\n"
      "  prove(p.n > 0)\n"
      "}\n"
      "fn main() Void { return }\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_INVARIANTS, &arena, &names, &graph, &prog);
    MsVerifyResult rules = {0};
    CHECK(ms_verify_check_rules(&prog, &arena, &rules));
    CHECK(rules.finding_count == 0);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, ".inRange : MsAlt_"));
    CHECK(span_contains(out, ".tag_bounds"));
    CHECK(span_contains(out, ".inRange_get_"));
    CHECK(span_contains(out, "MsSet.Valid"));
    CHECK(span_contains(out, "MsMap.Valid"));
    CHECK(span_contains(out, "theorem precondSafe_inc_"));
    CHECK(span_contains(out, "theorem invariant_Pos_add_pos_"));
    CHECK(span_contains(out, "(hInv_1 : ms_fn_"));
    CHECK(span_contains(out, "theorem verify_0_wave2_invariants"));
    CHECK(!span_contains(out, "(g_6 :"));
    CHECK(!span_contains(out, "-- @ms-verify-unverified"));
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 2. given/require inside verify loops must fail lifting (not reuse g_0 or emit invalid return ()). */
  static const char SRC_LOOP_GIVEN[] =
      "import given, require, prove from \"@std/test/verify.ms\"\n"
      "verify \"loop given\" {\n"
      "  var s = 0\n"
      "  for i in 0..3 {\n"
      "    x := given[Int]()\n"
      "    s = s + x\n"
      "  }\n"
      "  prove(s >= 0)\n"
      "}\n"
      "verify \"loop require\" {\n"
      "  var s = 0\n"
      "  for i in 0..3 {\n"
      "    require(i >= 0)\n"
      "    s = s + 1\n"
      "  }\n"
      "  prove(s == 3)\n"
      "}\n"
      "fn main() Void { return }\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_LOOP_GIVEN, &arena, &names, &graph, &prog);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, "-- @ms-verify-unverified verify_unit_case.ms:2 verify \"loop given\""));
    CHECK(span_contains(out, "-- @ms-verify-unverified verify_unit_case.ms:10 verify \"loop require\""));
    CHECK(!span_contains(out, "theorem verify_0_loop_given"));
    CHECK(!span_contains(out, "theorem verify_1_loop_require"));
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 3. MSV003 rejects var transition parameter and generic invariant method. */
  static const char SRC_BAD_VAR_TRANS[] =
      "type C { n Int }\n"
      "fn C.transition(var next &C) Bool { return next.n >= self.n }\n"
      "fn main() Void { return }\n";
  static const char SRC_BAD_GEN_INV[] =
      "type B[T] { v T }\n"
      "fn B[T].invariant() Bool { return true }\n"
      "fn main() Void { return }\n";
  const char *bad_laws[] = {SRC_BAD_VAR_TRANS, SRC_BAD_GEN_INV};
  for (size_t i = 0; i < MS_COUNT_OF(bad_laws); i++) {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(bad_laws[i], &arena, &names, &graph, &prog);
    MsVerifyResult rules = {0};
    CHECK(!ms_verify_check_rules(&prog, &arena, &rules));
    CHECK(has_code(&rules, "MSV003"));
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }
}

static void test_audit_wave3_recursion_require_and_errors(void) {
  /* 1. Self-recursion, mutual recursion, and their callers must never report proven/assumed. */
  static const char SRC_REC[] =
      "fn self_inf(x Int) Int { return self_inf(x) }\n"
      "fn call_inf(x Int) Int { return self_inf(x) }\n"
      "fn mut_a(x Int) Int { return mut_b(x) }\n"
      "fn mut_b(x Int) Int { return mut_a(x) }\n"
      "fn main() Void { return }\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_REC, &arena, &names, &graph, &prog);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, "{ name := \"self_inf\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 1, status := VerifyStatus.unverified"));
    CHECK(span_contains(out, "{ name := \"call_inf\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 2, status := VerifyStatus.unverified"));
    CHECK(span_contains(out, "{ name := \"mut_a\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 3, status := VerifyStatus.unverified"));
    CHECK(span_contains(out, "{ name := \"mut_b\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 4, status := VerifyStatus.unverified"));
    CHECK(!span_contains(out, "theorem faultFree_self_inf_"));
    CHECK(!span_contains(out, "theorem faultFree_mut_a_"));
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* 2. Runtime require() and its unguarded caller must not report VerifyStatus.proven. */
  static const char SRC_REQ[] =
      "import require from \"@std/test/verify.ms\"\n"
      "fn needs_pos(x Int) Int {\n"
      "  require(x > 0)\n"
      "  return x\n"
      "}\n"
      "fn bad_caller(x Int) Int { return needs_pos(x) }\n"
      "fn main() Void { return }\n";
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    MsGraph graph = {0};
    MsCheckProgram prog = {0};
    load_and_check(SRC_REQ, &arena, &names, &graph, &prog);
    MsStrBuild lean = ms_strbuild_new(), why = ms_strbuild_new();
    CHECK(ms_verify_emit_lean(&prog, 0, (MsSpan){0}, &lean, &why));
    const MsSpan out = ms_strbuild_span(&lean);
    CHECK(span_contains(out, "theorem precondSafe_needs_pos_"));
    CHECK(span_contains(out, "{ name := \"needs_pos\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 3, status := VerifyStatus.unverified"));
    CHECK(span_contains(out, "{ name := \"bad_caller\", kind := \"fn\", file := \"verify_unit_case.ms\", line := 6, status := VerifyStatus.unverified"));
    CHECK(!span_contains(out, "theorem faultFree_bad_caller_"));
    ms_strbuild_free(&lean);
    ms_strbuild_free(&why);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }
}

int main(void) {
  test_valid_laws_loops_and_lean_emission();
  test_structural_rule_diagnostics();
  test_malformed_law_signature();
  test_nested_records_strings_and_loop_families();
  test_collections_set_map_list_bytes();
  test_soundness_and_edge_case_regressions();
  test_closures_interfaces_and_rich_loops();
  test_nested_mutating_loops_and_remaining_ops();
  test_verify_soundness_hardening();
  test_impure_clone_and_typed_const_view();
  test_iface_view_lifting_after_mutation();
  test_round27_verify_encapsulation_and_defaults();
  test_round28_verify_soundness();
  test_audit_coll_soundness_and_lifting();
  test_audit_wave2_soundness_and_invariants();
  test_audit_wave3_recursion_require_and_errors();
  if (failures != 0) {
    (void)fprintf(stderr, "verify_unit: %d failures\n", failures);
    return 1;
  }
  return 0;
}
