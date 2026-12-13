/* Unit tests for compiler/hir: polymorphic Place-CFG construction, verifier, and CFG ownership/drop elaboration. */
#include <stdio.h>
#include "base/arena.h"
#include "base/intern.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/hir/hir.h"
#include "compiler/project/project.h"

static int failures = 0;

#define CHECK(cond)                                                                                  \
  do {                                                                                               \
    if (!(cond)) {                                                                                   \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                 \
      failures++;                                                                                    \
    }                                                                                                \
  } while (0)

static void run_hir_case(const char *source, uint32_t min_funcs, bool expect_flag, bool expect_drops, bool expect_moves) {
  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  const MsSpan file = ms_span_of_text("/hir_test.ms");
  const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(source)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions load_opts = {.overlay = &overlay};
  MsGraph graph = {0};
  ms_project_load(&arena, &names, file, &load_opts, &graph);
  if (graph.diagnostic_count != 0) {
    const MsSpan msg = graph.diagnostics[0].diag.message;
    (void)fprintf(stderr, "graph diag: %.*s\n", (int)msg.len, (const char *)msg.ptr);
  }
  CHECK(graph.diagnostic_count == 0);

  MsCheckProgram prog = {0};
  const MsCheckOptions chk_opts = {0};
  ms_check_graph_with(&prog, &names, &graph, &chk_opts);
  if (prog.diagnostics.len != 0) {
    const MsSpan msg = ms_string_span(&prog.diagnostics.ptr[0].message);
    (void)fprintf(stderr, "check diag: %.*s\n", (int)msg.len, (const char *)msg.ptr);
  }
  CHECK(prog.diagnostics.len == 0);

  HirProgram *hir = ms_hir_build_program(&prog);
  CHECK(hir != NULL);
  CHECK(hir->funcs.len >= min_funcs);

  MsStrBuild err = ms_strbuild_new();
  if (!ms_hir_verify_program(hir, &err)) {
    const MsSpan es = ms_strbuild_span(&err);
    (void)fprintf(stderr, "pre-own verify failed: %.*s\n", (int)es.len, (const char *)es.ptr);
    failures++;
  }

  HirOwnStats stats = {0};
  CHECK(ms_hir_own_program(&prog, hir, &stats));
  CHECK(stats.funcs == hir->funcs.len);
  if (expect_moves) CHECK(stats.moves_marked > 0);
  if (expect_drops) CHECK(stats.drops_inserted > 0);
  if (expect_flag) CHECK(stats.flags_allocated > 0);

  ms_strbuild_clear(&err);
  if (!ms_hir_verify_program(hir, &err)) {
    const MsSpan es = ms_strbuild_span(&err);
    (void)fprintf(stderr, "post-own verify failed: %.*s\n", (int)es.len, (const char *)es.ptr);
    failures++;
  }

  MsStrBuild dump = ms_strbuild_new();
  for (size_t i = 0; i < hir->funcs.len; i++) ms_hir_print_func(&hir->funcs.ptr[i], &names, &dump);
  CHECK(ms_strbuild_span(&dump).len > 0);

  ms_strbuild_free(&dump);
  ms_strbuild_free(&err);
  ms_hir_program_free(hir);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_place_overlaps(void) {
  HirFunc fn = {0};
  hir_local_list_push(&fn.locals, (HirLocalInfo){0});
  hir_local_list_push(&fn.locals, (HirLocalInfo){0});
  hir_proj_list_push(&fn.projs, (HirProj){.kind = HP_FIELD, .idx = 0});
  hir_proj_list_push(&fn.projs, (HirProj){.kind = HP_FIELD, .idx = 1});
  hir_proj_list_push(&fn.projs, (HirProj){.kind = HP_INDEX, .idx = 1});
  hir_proj_list_push(&fn.projs, (HirProj){.kind = HP_CONST_INDEX, .idx = 0});
  hir_place_list_push(&fn.places, (HirPlace){.root = 0, .proj_at = 0, .proj_len = 0}); /* 0: l0 */
  hir_place_list_push(&fn.places, (HirPlace){.root = 0, .proj_at = 0, .proj_len = 1}); /* 1: l0.0 */
  hir_place_list_push(&fn.places, (HirPlace){.root = 0, .proj_at = 1, .proj_len = 1}); /* 2: l0.1 */
  hir_place_list_push(&fn.places, (HirPlace){.root = 1, .proj_at = 0, .proj_len = 0}); /* 3: l1 */
  hir_place_list_push(&fn.places, (HirPlace){.root = 0, .proj_at = 2, .proj_len = 1}); /* 4: l0[l1] */
  hir_place_list_push(&fn.places, (HirPlace){.root = 0, .proj_at = 3, .proj_len = 1}); /* 5: l0[0] */

  CHECK(hir_place_overlaps(&fn, 0, 1));
  CHECK(hir_place_overlaps(&fn, 1, 0));
  CHECK(!hir_place_overlaps(&fn, 1, 2));
  CHECK(!hir_place_overlaps(&fn, 0, 3));
  CHECK(hir_place_overlaps(&fn, 4, 5));

  hir_place_list_free(&fn.places);
  hir_proj_list_free(&fn.projs);
  hir_local_list_free(&fn.locals);
}

int main(void) {
  test_place_overlaps();

  /* Case 1: control flow, loops, short-circuit, match, lambda, and owned String drops. */
  run_hir_case(
      "enum Choice {\n"
      "  A(x Int)\n"
      "  B\n"
      "}\n"
      "type Box {\n"
      "  value String\n"
      "}\n"
      "fn take(s String) UInt64 {\n"
      "  return s.length()\n"
      "}\n"
      "fn control(n Int, flag Bool) Int {\n"
      "  var acc = 0\n"
      "  var i = 0\n"
      "  while i < n {\n"
      "    i += 1\n"
      "    if i == 2 {\n"
      "      continue\n"
      "    }\n"
      "    acc += i\n"
      "    if flag and acc > 10 {\n"
      "      break\n"
      "    }\n"
      "  }\n"
      "  c := Choice.A(acc)\n"
      "  v := match c {\n"
      "    Choice.A(x) => x\n"
      "    Choice.B => 0\n"
      "  }\n"
      "  f := fn(k Int) Int { return k + 1 }\n"
      "  return f(v)\n"
      "}\n"
      "fn main() Void {\n"
      "  s := \"hello\"\n"
      "  b := Box(value: s)\n"
      "  _ := b.value.length()\n"
      "}\n",
      4, false, true, true);

  /* Case 2: conditional move in one branch allocates a drop flag + overwrite drops old String. */
  run_hir_case(
      "fn consume(s String) UInt64 {\n"
      "  return s.length()\n"
      "}\n"
      "fn cond_move(flag Bool) UInt64 {\n"
      "  var s = \"first\"\n"
      "  s = \"second\"\n"
      "  if flag {\n"
      "    n := consume(s)\n"
      "    return n\n"
      "  }\n"
      "  return 0\n"
      "}\n"
      "fn cond_merge(flag Bool) UInt64 {\n"
      "  s := \"hello\"\n"
      "  var r UInt64 = 0\n"
      "  if flag {\n"
      "    r = consume(s)\n"
      "  }\n"
      "  return r\n"
      "}\n",
      3, true, true, true);

  /* Case 3: for loop, list/map literals, interpolated string, and ms_hir_attach lifetime on MsCheckProgram. */
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    const char *src =
        "fn sum_items(xs List[Int]) String {\n"
        "  var total = 0\n"
        "  for x in xs {\n"
        "    total += x\n"
        "  }\n"
        "  return \"total={total}\"\n"
        "}\n"
        "fn main() Void {\n"
        "  nums := [1, 2, 3]\n"
        "  _ := sum_items(nums)\n"
        "}\n";
    const MsSpan file = ms_span_of_text("/hir_attach.ms");
    const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(src)};
    const MsOverlay overlay = {.files = &entry, .count = 1};
    const MsLoadOptions load_opts = {.overlay = &overlay};
    MsGraph graph = {0};
    ms_project_load(&arena, &names, file, &load_opts, &graph);
    CHECK(graph.diagnostic_count == 0);
    MsCheckProgram prog = {0};
    const MsCheckOptions chk_opts = {0};
    ms_check_graph_with(&prog, &names, &graph, &chk_opts);
    CHECK(prog.diagnostics.len == 0);
    HirProgram *h1 = ms_hir_attach(&prog);
    HirProgram *h2 = ms_hir_attach(&prog);
    CHECK(h1 != NULL && h1 == h2 && h1->funcs.len >= 2);
    MsStrBuild err = ms_strbuild_new();
    CHECK(ms_hir_verify_program(h1, &err));
    ms_strbuild_free(&err);
    ms_check_program_free(&prog); /* frees attached HIR automatically */
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  return failures == 0 ? 0 : 1;
}
