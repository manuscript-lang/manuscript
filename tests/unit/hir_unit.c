/* Unit tests for compiler/hir: polymorphic Place-CFG construction, verifier, and CFG ownership/drop elaboration. */
#include <stdio.h>
#include "overlay_source.h"
#include "base/alloc.h"
#include "base/arena.h"
#include "base/intern.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/hir/hir.h"
#include "compiler/project/project.h"
#include "compiler/project/project_internal.h"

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
  const MsSpan file = test_overlay_path(&arena, "hir_test.ms");
  CHECK(file.len != 0);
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
  HirDiagList diags = {0};
  CHECK(ms_hir_own_program(&prog, hir, &stats, &diags));
  CHECK(diags.len == 0);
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

  hir_diag_list_free(&diags);
  ms_strbuild_free(&dump);
  ms_strbuild_free(&err);
  ms_hir_program_free(hir);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void run_hir_diag_case(const char *source, HirDiagKind expected_kind) {
  MsArena arena = ms_arena_new();
  MsNames names = {0};
  ms_names_init(&names);
  const MsSpan file = test_overlay_path(&arena, "hir_diag.ms");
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
  CHECK(prog.diagnostics.len == 0);

  HirProgram *hir = ms_hir_build_program(&prog);
  CHECK(hir != NULL);
  HirOwnStats stats = {0};
  HirDiagList diags = {0};
  CHECK(!ms_hir_own_program(&prog, hir, &stats, &diags));
  bool found = false;
  for (size_t i = 0; i < diags.len; i++) {
    if (diags.ptr[i].kind == expected_kind) found = true;
  }
  CHECK(found);

  hir_diag_list_free(&diags);
  ms_hir_program_free(hir);
  ms_check_program_free(&prog);
  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_place_overlaps(void) {
  HirFunc fn = {0};
  hir_local_list_push(&fn.locals, (HirLocalInfo){0});
  hir_local_list_push(&fn.locals, (HirLocalInfo){0});
  const HirProj p_f0 = {.kind = HP_FIELD, .idx = 0};
  const HirProj p_f1 = {.kind = HP_FIELD, .idx = 1};
  const HirProj p_idx = {.kind = HP_INDEX, .idx = 1};
  const HirProj p_c0 = {.kind = HP_CONST_INDEX, .idx = 0};
  const HirPlaceId pl_l0 = hir_place_intern(&fn, 0, NULL, 0, MS_TY_NONE);
  const HirPlaceId pl_l0_dup = hir_place_intern(&fn, 0, NULL, 0, MS_TY_NONE);
  const HirPlaceId pl_f0 = hir_place_intern(&fn, 0, &p_f0, 1, MS_TY_NONE);
  const HirPlaceId pl_f0_dup = hir_place_intern(&fn, 0, &p_f0, 1, MS_TY_NONE);
  const HirPlaceId pl_f1 = hir_place_intern(&fn, 0, &p_f1, 1, MS_TY_NONE);
  const HirPlaceId pl_l1 = hir_place_intern(&fn, 1, NULL, 0, MS_TY_NONE);
  const HirPlaceId pl_idx = hir_place_intern(&fn, 0, &p_idx, 1, MS_TY_NONE);
  const HirPlaceId pl_c0 = hir_place_intern(&fn, 0, &p_c0, 1, MS_TY_NONE);

  CHECK(pl_l0 == pl_l0_dup);
  CHECK(pl_f0 == pl_f0_dup);
  CHECK(hir_place_overlaps(&fn, pl_l0, pl_f0));
  CHECK(hir_place_overlaps(&fn, pl_f0, pl_l0));
  CHECK(hir_place_is_strict_ancestor(&fn, pl_l0, pl_f0));
  CHECK(!hir_place_is_strict_ancestor(&fn, pl_f0, pl_l0));
  CHECK(!hir_place_is_strict_ancestor(&fn, pl_l0, pl_l0));
  CHECK(!hir_place_overlaps(&fn, pl_f0, pl_f1));
  CHECK(!hir_place_overlaps(&fn, pl_l0, pl_l1));
  CHECK(hir_place_overlaps(&fn, pl_idx, pl_c0));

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
    const MsSpan file = test_overlay_path(&arena, "hir_attach.ms");
    CHECK(file.len != 0);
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

  /* Case 4: field-sensitive partial move leaves sibling field live and drops it cleanly. */
  run_hir_case(
      "type Pair {\n"
      "  first String\n"
      "  second String\n"
      "}\n"
      "fn take(s String) UInt64 {\n"
      "  return s.length()\n"
      "}\n"
      "fn split_pair() UInt64 {\n"
      "  p := Pair(first: \"a\", second: \"b\")\n"
      "  n := take(p.first)\n"
      "  return n + p.second.length()\n"
      "}\n",
      2, false, true, true);

  /* Case 5: use-after-move of a moved field is detected by place-level HIR ownership. */
  run_hir_diag_case(
      "type Pair {\n"
      "  first String\n"
      "  second String\n"
      "}\n"
      "fn take(s String) UInt64 {\n"
      "  return s.length()\n"
      "}\n"
      "fn bad_field_move() UInt64 {\n"
      "  p := Pair(first: \"a\", second: \"b\")\n"
      "  n := take(p.first)\n"
      "  return n + take(p.first)\n"
      "}\n",
      HDIAG_USE_AFTER_MOVE);

  /* Case 6: moving whole record after moving one field reports HDIAG_PARTIAL_MOVE. */
  run_hir_diag_case(
      "type Pair {\n"
      "  first String\n"
      "  second String\n"
      "}\n"
      "fn take_str(s String) UInt64 {\n"
      "  return s.length()\n"
      "}\n"
      "fn take_pair(p Pair) UInt64 {\n"
      "  return p.second.length()\n"
      "}\n"
      "fn bad_whole_move() UInt64 {\n"
      "  p := Pair(first: \"a\", second: \"b\")\n"
      "  n := take_str(p.first)\n"
      "  return n + take_pair(p)\n"
      "}\n",
      HDIAG_PARTIAL_MOVE);

  /* Case 7: mutating a variable while an alias borrow is live reports HDIAG_MUTATE_WHILE_BORROWED. */
  run_hir_diag_case(
      "fn bad_mutate_borrowed() UInt64 {\n"
      "  var s = \"hello\"\n"
      "  r := s\n"
      "  n := s.length()\n"
      "  s = \"world\"\n"
      "  return n + r.length()\n"
      "}\n",
      HDIAG_MUTATE_WHILE_BORROWED);

  /* Case 8: HS_STORAGE_DEAD on a statically LIVE local with an allocated drop flag must clear its flag to false. */
  {
    MsArena arena = ms_arena_new();
    MsNames names = {0};
    ms_names_init(&names);
    const char *src =
        "fn take(s String) UInt64 {\n"
        "  return s.length()\n"
        "}\n"
        "fn dead_clears_flag(cond Bool) UInt64 {\n"
        "  var s = \"hello\"\n"
        "  if cond {\n"
        "    _ := take(s)\n"
        "  }\n"
        "  s = \"world\"\n"
        "  return s.length()\n"
        "}\n";
    const MsSpan file = test_overlay_path(&arena, "hir_dead_flag.ms");
    CHECK(file.len != 0);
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
    HirProgram *hir = ms_hir_build_program(&prog);
    CHECK(hir != NULL);
    HirOwnStats stats = {0};
    HirDiagList diags = {0};
    CHECK(ms_hir_own_program(&prog, hir, &stats, &diags));
    CHECK(diags.len == 0 && stats.flags_allocated > 0);
    bool saw_dead_clear = false;
    for (size_t fi = 0; fi < hir->funcs.len; fi++) {
      const HirFunc *fn = &hir->funcs.ptr[fi];
      for (size_t bi = 0; bi < fn->blocks.len; bi++) {
        const HirBlockData *bb = &fn->blocks.ptr[bi];
        for (size_t si = 1; si < bb->stmts.len; si++) {
          const HirStmt prev = bb->stmts.ptr[si - 1];
          const HirStmt cur = bb->stmts.ptr[si];
          if (cur.kind == HS_STORAGE_DEAD && prev.kind == HS_SET_FLAG && !prev.flag_val) saw_dead_clear = true;
        }
      }
    }
    CHECK(saw_dead_clear);
    hir_diag_list_free(&diags);
    ms_hir_program_free(hir);
    ms_check_program_free(&prog);
    ms_names_free(&names);
    ms_arena_free(&arena);
  }

  /* Frontend soundness regressions: generic invariance/modes, Data on look-records, interface &T return,
   * map literal Hashable & ownership checks, generic alias bounds, and borrowed Result field `?`. */
  {
    static const char *const BAD_CASES[] = {
        "fn bad_list[T](xs List[T]) List[T?] { return xs }\n",
        "fn bad_fn_mode[T](x &T, mutate fn(var &T) Void) Void {\n\treadonly fn(&T) Void := mutate\n\treadonly(x)\n}\n",
        "fn bad_fn_var[T](cb fn(T) Void) Void {\n\topt_cb fn(T?) Void := cb\n\topt_cb(null)\n}\n",
        "import Data from \"@std/core.ms\"\ntype View { s &String }\nfn require_data[T Data](x T) Void { return }\nfn main() Void {\n\ts := \"hello\"\n\tv := View(s: s)\n\trequire_data(v)\n}\n",
        "fn main() Void {\n\tm := {1.5: \"a\"}\n\tvoid m.length()\n}\n",
        "type HashMap[K Hashable, V] = Map[K, V]\nfn f(m &HashMap[Float, Int]) Void { return }\n",
        "fn steal(s &String) Map[String, String] { return {\"k\": s} }\n",
        "fn escape_fn(f fn() Int) Map[String, fn() Int] { return {\"k\": f} }\n",
        "type Box { res Int! }\nfn f(b &Box) Int! {\n\tv := b.res?\n\treturn ok(v)\n}\n",
        "import Shared, shared from \"@std/shared.ms\"\nfn main() Bool {\n\ta := shared(fn(x Int) Int => x)\n\tb := shared(fn(x Int) Int => x)\n\treturn a == b\n}\n",
        "fn main(x Int) Int {\n\treturn match x {\n\t\t16 => 1\n\t\t0x10 => 2\n\t\t_ => 3\n\t}\n}\n",
        "fn main() Int {\n\tf := fn(a Int = 1, b Int) Int => a + b\n\treturn f(b: 2)\n}\n",
        "type Res { id Int }\nfn move Res.close() Void! { return ok(void) }\nfn f(xs &List[Res]) Void {\n\talias := xs\n\tfor r in alias { void r.id }\n}\n",
        "fn bad_ref[T Comparable](hold y &T, x &T) &T { return x }\n",
        "type HashList[T Hashable] = List[T]\nfn f(xs HashList[Float]) Void { return }\n",
        "import Data from \"@std/core.ms\"\nfn need_data[T Data](x T) Void { void x }\nfn bad(f Array[fn() Int, 2]) Void { need_data(f) }\n",
        "fn need_clone[T Clonable](x T) Void { void x }\nfn bad[T](a Array[T, 2]) Void { need_clone(a) }\n",
        "fn apply[T](f fn(T) Int, x T) Int { return f(x) }\nfn takes_var(var s &String) Int {\n\ts = \"x\"\n\treturn 1\n}\nfn main() Int {\n\ts := \"hi\"\n\treturn apply(takes_var, s)\n}\n",
        "fn plain(x Int) Int { return x }\nfn main() Int { return plain[Int](1) }\n",
        "type Res { id Int }\nfn move Res.close() Void! { return ok(void) }\ntype Holder { r Res\ns String }\nfn steal(var h &Holder) Res { part := h.r\nreturn part }\n",
        "fn apply[T](f fn(T) Int, x T) Int { return f(x) }\nfn main() Int {\n\ts := \"hi\"\n\treturn apply(fn(var a &String) Int {\n\t\ta = \"x\"\n\t\treturn 1\n\t}, s)\n}\n",
        "fn borrow_str(hold s &String) &String { return s }\nfn bad() Void {\n\ttext := \"a--b--c\"\n\tvar delim = \"--\"\n\tr := borrow_str(delim)\n\tfor p in text.split(r) {\n\t\tdelim = \"++\"\n\t\tvoid p\n\t}\n}\n",
        "fn bad() Void {\n\tvar m = {\"a\": 1, \"b\": 2}\n\tmutate := fn() Void { m.clear() }\n\tfor k in m {\n\t\tmutate()\n\t\tvoid k\n\t}\n}\n",
        "type Key { name &String }\nfn dupe[T Hashable](x &T) T { return x.clone() }\nfn bad(s &String) Key { return dupe(Key(name: s)) }\n",
        "import Data from \"@std/core.ms\"\nimport JsonValue from \"@std/data/json.ms\"\ntype View { name &String }\nfn View.to_json() JsonValue { return JsonValue.Null }\nfn need_data[T Data](x T) Void { void x }\nfn bad(s &String) Void { need_data(View(name: s)) }\n",
        "interface Picker { fn pick(hold other &String) &String }\ntype Box { s String }\nfn hold Box.pick(hold other &String) &String { return self.s }\nfn use_p[T Picker](tmp T, hold s &String) &String { return tmp.pick(s) }\nfn bad(b Box, hold s &String) &String { return use_p(b, s) }\n",
        "type Res { id Int }\nfn move Res.close() Void! { return ok(void) }\ninterface Getter { fn get() Res }\ntype Holder { r Res }\nfn hold Holder.get() &Res { return self.r }\nfn use_g(g Getter) Res { return g.get() }\nfn bad(h Holder) Res { return use_g(h) }\n",
        "type View { name &String }\ninterface Getter { fn get() View }\ntype Box { s String }\nfn hold Box.get() View { return View(name: self.s) }\nfn use_g[T Getter](tmp T) View { return tmp.get() }\nfn bad(b Box) View { return use_g(b) }\n",
        "fn bad() &String {\n\tm := {\"a\": \"hello\"}\n\tfor e in m.entries() { return e.key }\n\treturn \"\"\n}\n",
        "type Res { id Int }\nfn move Res.close() Void! { return ok(void) }\nfn bad(m Map[String, Res]) Void {\n\tfor e in m {\n\t\tr := e.value\n\t\tvoid r.close()\n\t}\n}\n",
        "type Res { id Int }\nfn move Res.close() Void! { return ok(void) }\nfn bad(r &Res) fn() Int {\n\tinner := fn() Int => r.id\n\treturn fn() Int => inner()\n}\n",
        "fn bad(xs &List[Int]) &Int { return xs[0] }\n",
        "type Box { s String }\nfn move Box.close() Void! { return ok(void) }\ntype Holder { b Box }\nfn hold Holder.get() &Box? { return self.b }\nfn make_holder() Holder { return Holder(b: Box(s: \"hi\")) }\nfn bad() Void {\n\tv := make_holder().get()\n\tvoid v\n}\n",
        "type View { s &String }\nfn bad(hold s &String) &View {\n\tviews := [View(s: s)]\n\treturn views[0]\n}\n",
        "type Res { id Int }\nfn move Res.close() Void! { return ok(void) }\nfn move Res.consume() Void { void self.close() }\nfn call_twice(f fn() Void) Void {\n\tf()\n\tf()\n}\nfn bad(r Res) Void { call_twice(r.consume) }\n",
        "fn bad(xs &List[Int]) Void {\n\tf := xs.clear\n\tf()\n}\n",
        "interface Mutator {\n\tvar fn clear() Void\n}\nfn bad[T Mutator](m &T) Void {\n\tf := m.clear\n\tf()\n}\n",
        "import Closeable from \"@std/core.ms\"\nfn bad[T Closeable](r T) Void {\n\tf := r.close\n\tvoid f()\n\tvoid f()\n}\n",
        "type Holder {\n\tview &String\n\towned List[Int]\n}\nfn hold Holder.get_owned() &List[Int] { return self.owned }\nfn bad(hold s &String) &List[Int] {\n\th := Holder(view: s, owned: [1, 2])\n\treturn h.get_owned()\n}\n",
    };
    for (size_t ci = 0; ci < sizeof(BAD_CASES) / sizeof(BAD_CASES[0]); ci++) {
      MsArena arena = ms_arena_new();
      MsNames names = {0};
      ms_names_init(&names);
      const MsSpan file = test_overlay_path(&arena, "frontend_soundness_case.ms");
      CHECK(file.len != 0);
      const MsOverlayFile entry = {.path = file, .text = ms_span_of_text(BAD_CASES[ci])};
      const MsOverlay overlay = {.files = &entry, .count = 1};
      const MsLoadOptions load_opts = {.overlay = &overlay};
      MsGraph graph = {0};
      ms_project_load(&arena, &names, file, &load_opts, &graph);
      CHECK(graph.diagnostic_count == 0);
      MsCheckProgram prog = {0};
      const MsCheckOptions chk_opts = {0};
      ms_check_graph_with(&prog, &names, &graph, &chk_opts);
      if (prog.diagnostics.len == 0) ms_hir_check(&prog);
      CHECK(prog.diagnostics.len > 0);
      ms_check_program_free(&prog);
      ms_names_free(&names);
      ms_arena_free(&arena);
    }
  }

  /* Regression: ms_toml_parse must not read past end of buffer on dotted key at EOF ("a."). */
  {
    MsArena arena = ms_arena_new();
    uint8_t *buf = ms_alloc(2);
    buf[0] = 'a';
    buf[1] = '.';
    TomlDocument doc = {0};
    MsPos err_at = {0};
    MsSpan err_text = {0};
    CHECK(!ms_toml_parse(&arena, ms_span_of(buf, 2), 0, &doc, &err_at, &err_text));
    CHECK(err_text.len > 0);
    ms_toml_free(&doc);
    ms_free(buf);
    ms_arena_free(&arena);
  }

  return failures == 0 ? 0 : 1;
}
