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
      "verify \"bad symbolic\" {\n"
      "  f := given[fn() Void]()\n"
      "  void f\n"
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

int main(void) {
  test_valid_laws_loops_and_lean_emission();
  test_structural_rule_diagnostics();
  test_malformed_law_signature();
  if (failures != 0) {
    (void)fprintf(stderr, "verify_unit: %d failures\n", failures);
    return 1;
  }
  return 0;
}
