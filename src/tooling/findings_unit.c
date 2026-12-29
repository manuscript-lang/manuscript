/* Unit test of the terminal diagnostic report: an absolute file is a location already, so the source root
 * is not prefixed onto it. */
#include <stdio.h>

#include "base/arena.h"
#include "base/file.h"
#include "base/path.h"
#include "base/strbuild.h"
#include "compiler/syntax/lex.h"
#include "tooling/checked_input.h"
#include "tooling/decl_header.h"
#include "tooling/findings.h"
#include "tooling/format.h"
#include "tooling/json_value.h"
#include "tooling/lint.h"
#include "tooling/occurrence.h"
#include "tooling/partial.h"

static int failures = 0;

#define CHECK(condition)                                                                                     \
  do {                                                                                                       \
    if (!(condition)) {                                                                                      \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static bool starts_with(MsSpan text, MsSpan prefix) {
  if (text.len < prefix.len) {
    return false;
  }
  for (size_t index = 0; index < prefix.len; index++) {
    if (text.ptr[index] != prefix.ptr[index]) {
      return false;
    }
  }
  return true;
}

static bool has_substr(MsSpan text, const char *needle) {
  size_t at = 0;
  return ms_span_find(text, ms_span_of_text(needle), &at);
}

static Finding one(MsSpan file, const char *phase, const char *message) {
  return (Finding){.file = file, .phase = phase, .diag = {.pos = {.line = 1, .column = 1},
                                                          .message = ms_span_of_text(message)}};
}

/* An empty graph never allocated its diagnostic list. Sorting that range must not add zero to a null pointer. */
static void test_empty_graph_does_not_sort_null(void) {
  MsGraph graph = {0};
  FindingList findings = {0};
  finding_add_graph(&graph, &findings);
  CHECK(findings.len == 0 && findings.ptr == NULL);
}

static void test_absolute_file_is_not_prefixed(void) {
  MsString cwd = ms_string_empty();
  CHECK(ms_dir_current(&cwd));
  MsStrBuild missing = ms_strbuild_new();
  ms_path_join(ms_string_span(&cwd), ms_span_of_text("no-such-file.ms"), &missing);
  const MsSpan file = ms_strbuild_span(&missing);
  CHECK(ms_path_is_absolute(file));

  Finding stored = one(file, "resolution", "file not found");
  FindingList findings = {.ptr = &stored, .len = 1, .cap = 1};
  MsStrBuild err = ms_strbuild_new();
  finding_terminal_text(&err, ms_string_span(&cwd), &findings, false);
  const MsSpan text = ms_strbuild_span(&err);

  MsStrBuild doubled = ms_strbuild_new();
  ms_path_append_joined(&doubled, ms_string_span(&cwd), file);
  CHECK(!starts_with(text, ms_strbuild_span(&doubled)));
  CHECK(starts_with(text, file));
  CHECK(text.len > file.len && text.ptr[file.len] == ':');

  ms_strbuild_free(&doubled);
  ms_strbuild_free(&err);
  ms_strbuild_free(&missing);
  ms_string_release(&cwd);
}

static void test_relative_file_keeps_the_root(void) {
  Finding stored = one(ms_span_of_text("main.ms"), "type", "nope");
  stored.diag.pos.line = 2;
  stored.diag.pos.column = 3;
  FindingList findings = {.ptr = &stored, .len = 1, .cap = 1};
  MsStrBuild err = ms_strbuild_new();
  finding_terminal_text(&err, ms_span_of_text("/proj"), &findings, false);
  const MsSpan text = ms_strbuild_span(&err);
  const MsSpan expect = ms_span_of_text("/proj/main.ms:2:3: type: nope");
  CHECK(starts_with(text, expect));
  ms_strbuild_free(&err);
}

static void test_package_file_has_no_root(void) {
  Finding stored = one(ms_span_of_text("@pkg/lib.ms"), "resolution", "missing");
  FindingList findings = {.ptr = &stored, .len = 1, .cap = 1};
  MsStrBuild err = ms_strbuild_new();
  finding_terminal_text(&err, ms_span_of_text("/proj"), &findings, false);
  const MsSpan text = ms_strbuild_span(&err);
  CHECK(starts_with(text, ms_span_of_text("@pkg/lib.ms:1:1: resolution: missing")));
  ms_strbuild_free(&err);
}

static void test_json_utf16_surrogates(void) {
  MsArena arena = ms_arena_new();
  CHECK(ms_json_parse(&arena, ms_span_of_text("\"\\uD800\"")) == NULL);
  CHECK(ms_json_parse(&arena, ms_span_of_text("\"\\uD800\\u0041\"")) == NULL);
  CHECK(ms_json_parse(&arena, ms_span_of_text("\"\\uD800x\"")) == NULL);
  CHECK(ms_json_parse(&arena, ms_span_of_text("\"\\uDC00\"")) == NULL);
  CHECK(ms_json_parse(&arena, ms_span_of_text("\"\\uDFFF\"")) == NULL);
  const MsJson *ok = ms_json_parse(&arena, ms_span_of_text("\"\\uD83D\\uDE00\""));
  CHECK(ok != NULL && ok->kind == MS_JSON_STRING);
  if (ok != NULL) {
    CHECK(ms_span_is_text(ok->text, "\xF0\x9F\x98\x80"));
  }
  ms_arena_free(&arena);
}

static void test_format_inline_block_comments(void) {
  MsArena arena = ms_arena_new();
  const char *src = "fn f(x Int) List[Int] {\n"
                    "\t/* a */ // trailing comment that is long enough to exceed the formatter wrap width limit cleanly here\n"
                    "\treturn [\n"
                    "\t\t/* note */\n"
                    "\t\tx,\n"
                    "\t\t2,\n"
                    "\t]\n"
                    "}\n";
  MsStrBuild out1 = ms_strbuild_new();
  MsDiag diag = {0};
  CHECK(ms_format(&arena, ms_span_of_text(src), &out1, &diag));
  const MsSpan first = ms_strbuild_span(&out1);
  CHECK(has_substr(first, "/* a */"));
  CHECK(has_substr(first, "// trailing comment"));
  CHECK(has_substr(first, "/* note */"));
  MsStrBuild out2 = ms_strbuild_new();
  CHECK(ms_format(&arena, first, &out2, &diag));
  CHECK(ms_span_equal(first, ms_strbuild_span(&out2)));
  ms_strbuild_free(&out2);
  ms_strbuild_free(&out1);
  ms_arena_free(&arena);
}

static bool apply_single_fix(MsArena *arena, const char *filename, const char *src, const char *code, MsStrBuild *out) {
  MsString tmp = ms_temp_dir();
  MsStrBuild path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text(filename), &path);
  const MsOverlayFile entry = {.path = ms_strbuild_span(&path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  bool matched = false;
  if (ms_checked_input_load_with(arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts) && checked.checked) {
    MsLintFindingList lint = {0};
    ms_lint_modules(arena, &checked.program, &checked.graph.lint, &lint);
    for (size_t i = 0; i < lint.len; i++) {
      if (!ms_span_is_text(ms_span_of_text(lint.ptr[i].code), code) || !lint.ptr[i].has_fix) continue;
      const MsSpan raw = ms_span_of_text(src);
      const size_t lo = lint.ptr[i].fix_pos.offset;
      const size_t hi = lint.ptr[i].fix_end.offset;
      if (lo <= hi && hi <= raw.len) {
        ms_strbuild_append(out, ms_span_of(raw.ptr, lo));
        ms_strbuild_append(out, lint.ptr[i].replacement);
        ms_strbuild_append(out, ms_span_of(raw.ptr + hi, raw.len - hi));
        matched = true;
        break;
      }
    }
    ms_lint_finding_list_free(&lint);
  }
  ms_checked_input_free(&checked);
  ms_strbuild_free(&path);
  ms_string_release(&tmp);
  return matched;
}

static bool checks_cleanly(MsArena *arena, const char *filename, MsSpan src) {
  MsString tmp = ms_temp_dir();
  MsStrBuild path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text(filename), &path);
  const MsOverlayFile entry = {.path = ms_strbuild_span(&path), .text = src};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  const bool ok = ms_checked_input_load_with(arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts) &&
                  checked.checked && checked.findings.len == 0;
  ms_checked_input_free(&checked);
  ms_strbuild_free(&path);
  ms_string_release(&tmp);
  return ok;
}

static bool has_lint_code(MsArena *arena, const char *filename, const char *src, const char *code) {
  MsString tmp = ms_temp_dir();
  MsStrBuild path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text(filename), &path);
  const MsOverlayFile entry = {.path = ms_strbuild_span(&path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  bool found = false;
  CHECK(ms_checked_input_load_with(arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts) && checked.checked);
  if (checked.checked) {
    MsLintFindingList lint = {0};
    ms_lint_modules(arena, &checked.program, &checked.graph.lint, &lint);
    for (size_t i = 0; i < lint.len; i++) {
      if (ms_span_is_text(ms_span_of_text(lint.ptr[i].code), code)) {
        found = true;
        break;
      }
    }
    ms_lint_finding_list_free(&lint);
  }
  ms_checked_input_free(&checked);
  ms_strbuild_free(&path);
  ms_string_release(&tmp);
  return found;
}

static void test_lint_paren_fixes(void) {
  MsArena arena = ms_arena_new();
  /* MSL173: parenthesized operand + compound keep expression inside outer multiplication. */
  const char *src173 = "fn f(a, b Int) Int {\n\treturn (a + b).to_int() * 2\n}\n";
  MsStrBuild fixed173 = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_173.ms", src173, "MSL173", &fixed173));
  CHECK(has_substr(ms_strbuild_span(&fixed173), "return (a + b) * 2"));
  CHECK(checks_cleanly(&arena, "findings_unit_173_fixed.ms", ms_strbuild_span(&fixed173)));
  ms_strbuild_free(&fixed173);

  /* MSL118: parenthesized receiver in length() == 0. */
  const char *src118 = "fn f(xs List[Int]) Bool {\n\treturn (xs).length() == 0\n}\n";
  MsStrBuild fixed118 = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_118.ms", src118, "MSL118", &fixed118));
  CHECK(has_substr(ms_strbuild_span(&fixed118), "return xs.is_empty()"));
  CHECK(checks_cleanly(&arena, "findings_unit_118_fixed.ms", ms_strbuild_span(&fixed118)));
  ms_strbuild_free(&fixed118);

  /* MSL126: parenthesized returned variable balances the closing paren cleanly. */
  const char *src126a = "fn f(a Int) Int {\n\tx := a + 1\n\treturn (x)\n}\n";
  MsStrBuild fixed126a = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_126a.ms", src126a, "MSL126", &fixed126a));
  CHECK(has_substr(ms_strbuild_span(&fixed126a), "return a + 1"));
  CHECK(checks_cleanly(&arena, "findings_unit_126a_fixed.ms", ms_strbuild_span(&fixed126a)));
  ms_strbuild_free(&fixed126a);

  const char *src126b = "fn f(a, b Int) Int {\n\tx := (\n\t\ta\n\t\t+ b\n\t)\n\treturn x\n}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_126b.ms", src126b, "MSL126"));
  ms_arena_free(&arena);
}

static void test_lint_idiom_soundness(void) {
  MsArena arena = ms_arena_new();
  /* MSL164: receiver mutation must not suggest dropping `.clone()`. */
  const char *src164 = "type Buf {\n"
                       "\tn Int\n"
                       "}\n\n"
                       "fn var Buf.bump() Int {\n"
                       "\tself.n += 1\n"
                       "\treturn self.n\n"
                       "}\n\n"
                       "fn f(b Buf) Int {\n\treturn b.clone().bump()\n}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_164.ms", src164, "MSL164"));

  /* MSL169: destructuring or reassignment before loop must suppress hoisting capacity. */
  const char *src169a = "fn pair() List[Int] {\n\treturn [10, 20]\n}\n\n"
                        "fn f() List[Int] {\n"
                        "\tvar out = List[Int]()\n"
                        "\t[m, n] := pair()\n"
                        "\tfor i in 0..(m + n) {\n"
                        "\t\tout.append(i)\n"
                        "\t\tout.append(i)\n"
                        "\t}\n"
                        "\treturn out\n"
                        "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_169a.ms", src169a, "MSL169"));

  const char *src169b = "fn f() List[Int] {\n"
                        "\tvar n = 1\n"
                        "\tvar out = List[Int]()\n"
                        "\tn = 20\n"
                        "\tfor i in 0..n {\n"
                        "\t\tout.append(i)\n"
                        "\t\tout.append(i)\n"
                        "\t}\n"
                        "\treturn out\n"
                        "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_169b.ms", src169b, "MSL169"));

  /* MSL169/MSL172: non-constructor 0-arg calls like base.clone() are not fresh empty containers. */
  const char *src169c = "fn f(base, more &List[Int]) List[Int] {\n"
                        "\tvar out = base.clone()\n"
                        "\tfor x in more {\n"
                        "\t\ty := x + 1\n"
                        "\t\tout.append(y)\n"
                        "\t}\n"
                        "\treturn out\n"
                        "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_169c.ms", src169c, "MSL169"));

  const char *src169d = "fn next_count() Int { return 20 }\n\n"
                        "fn f() List[Int] {\n"
                        "\tvar out = List[Int]()\n"
                        "\tfor i in 0..next_count() {\n"
                        "\t\ty := i + 1\n"
                        "\t\tout.append(y)\n"
                        "\t}\n"
                        "\treturn out\n"
                        "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_169d.ms", src169d, "MSL169"));

  const char *src172 = "fn f(base &List[String]) String {\n"
                       "\tvar out = base.clone()\n"
                       "\tout.append(\"tail\")\n"
                       "\treturn out.join(\"\")\n"
                       "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_172.ms", src172, "MSL172"));

  /* MSL164/MSL165: sibling move, nested move/var calls, lambdas, and collection moves must suppress autofix. */
  const char *src164_move = "fn read_and_consume(b &List[Int], a List[Int]) UInt {\n"
                            "\treturn a.length() + b.length()\n"
                            "}\n"
                            "fn f() UInt {\n"
                            "\txs := [1, 2]\n"
                            "\treturn read_and_consume(xs.clone(), xs)\n"
                            "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_164_move.ms", src164_move, "MSL164"));

  const char *src165_move = "import Bytes from \"@std/bytes.ms\"\n"
                            "fn read_and_consume_str(b &Bytes, a String) UInt {\n"
                            "\treturn a.length() + b.length()\n"
                            "}\n"
                            "fn f() UInt {\n"
                            "\ts := \"hello\"\n"
                            "\treturn read_and_consume_str(s.to_bytes(), s)\n"
                            "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_165_move.ms", src165_move, "MSL165"));

  const char *src164_nested = "fn take_list(a List[Int]) UInt { return a.length() }\n"
                              "fn pair(b &List[Int], n UInt) UInt { return n + b.length() }\n"
                              "fn f() UInt {\n"
                              "\txs := [1, 2]\n"
                              "\treturn pair(xs.clone(), take_list(xs))\n"
                              "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_164_nested.ms", src164_nested, "MSL164"));

  const char *src164_lambda = "fn with_cb(b &List[Int], cb fn() Void) UInt {\n"
                              "\tcb()\n"
                              "\treturn b.length()\n"
                              "}\n"
                              "fn f() UInt {\n"
                              "\tvar xs = [1, 2]\n"
                              "\treturn with_cb(xs.clone(), fn() Void { xs.append(3) })\n"
                              "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_164_lambda.ms", src164_lambda, "MSL164"));

  const char *src164_list = "fn pair_list(b &List[Int], nested &List[List[Int]]) UInt {\n"
                            "\treturn nested.length() + b.length()\n"
                            "}\n"
                            "fn f() UInt {\n"
                            "\txs := [1, 2]\n"
                            "\treturn pair_list(xs.clone(), [xs])\n"
                            "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_164_list.ms", src164_list, "MSL164"));

  const char *src164_ok = "fn read_two(a, b &List[Int]) UInt {\n"
                          "\treturn a.length() + b.length()\n"
                          "}\n"
                          "fn f() UInt {\n"
                          "\txs := [1, 2]\n"
                          "\treturn read_two([3, 4], xs.clone())\n"
                          "}\n";
  MsStrBuild fixed164 = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_164_ok.ms", src164_ok, "MSL164", &fixed164));
  CHECK(has_substr(ms_strbuild_span(&fixed164), "read_two([3, 4], xs)"));
  CHECK(checks_cleanly(&arena, "findings_unit_164_ok_fixed.ms", ms_strbuild_span(&fixed164)));
  ms_strbuild_free(&fixed164);
  ms_arena_free(&arena);
}

static void test_decl_header_quoted_defaults(void) {
  MsArena arena = ms_arena_new();
  const MsSpan params1[2] = {ms_span_of_text("String"), ms_span_of_text("Int")};
  const MsSigTypes types1 = {.params = params1, .count = 2, .result = ms_span_of_text("Int")};
  const MsSpan out1 =
      ms_signature_text(&arena, ms_span_of_text("fn join[T](sep String = \",)\", x T) T"), ms_span_of_text("join"), &types1);
  CHECK(ms_span_is_text(out1, "[T](sep String = \",)\", x Int) Int"));

  const MsSpan params2[2] = {ms_span_of_text("Map[String, Int]"), ms_span_of_text("Bool")};
  const MsSigTypes types2 = {.params = params2, .count = 2, .result = ms_span_of_text("Bool")};
  const MsSpan out2 = ms_signature_text(&arena, ms_span_of_text("fn cfg[T](m Map[String, Int] = {\"a\": 1, \"b\": 2}, ok T) T"),
                                        ms_span_of_text("cfg"), &types2);
  CHECK(ms_span_is_text(out2, "[T](m Map[String, Int] = {\"a\": 1, \"b\": 2}, ok Bool) Bool"));
  const MsSpan params3[3] = {ms_span_of_text("UInt8"), ms_span_of_text("String"), ms_span_of_text("String")};
  const MsSigTypes types3 = {.params = params3, .count = 3, .result = ms_span_of_text("String")};
  const MsSpan hdr3 = ms_declaration_header(
      &arena, ms_span_of_text("fn scan[T](ch UInt8 = b')', sep String = r\"\\\", x T) T {\n\treturn x\n}\n"), 3);
  CHECK(has_substr(hdr3, "x T) T"));
  const MsSpan out3 = ms_signature_text(&arena, hdr3, ms_span_of_text("scan"), &types3);
  CHECK(has_substr(out3, "x String) String"));
  const MsSpan hdr4 = ms_declaration_header(&arena, ms_span_of_text("fn brace(ch UInt8 = b'{') Int {\n\treturn 1\n}\n"), 3);
  CHECK(has_substr(hdr4, ") Int"));
  ms_arena_free(&arena);
}

static void test_json_string_invalid_utf8(void) {
  MsStrBuild out = ms_strbuild_new();
  const uint8_t raw[] = {'a', 0xFF, 'b', 0xC3, 'c', 0xEF, 0xBF, 0xBD, 'd'};
  ms_json_string(&out, ms_span_of(raw, sizeof(raw)));
  const uint8_t expected[] = {'"', 'a', '\\', 'u', 'f', 'f', 'f', 'd', 'b', '\\', 'u', 'f', 'f', 'f', 'd', 'c', 0xEF,
                              0xBF, 0xBD, 'd', '"'};
  CHECK(ms_span_equal(ms_strbuild_span(&out), ms_span_of(expected, sizeof(expected))));
  ms_strbuild_free(&out);
}

static void test_lint_terse_soundness(void) {
  MsArena arena = ms_arena_new();
  /* MSL127: parenthesized RHS must retain balanced parens in compound assignment autofix. */
  const char *src127a = "fn f(var m &Map[String, Int], k &String, a, b Int) Void {\n"
                        "\tm[k.clone()] = m[k] - (a + b)\n"
                        "}\n";
  MsStrBuild fixed127a = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_127a.ms", src127a, "MSL127", &fixed127a));
  CHECK(has_substr(ms_strbuild_span(&fixed127a), "m[k] -= (a + b)"));
  CHECK(checks_cleanly(&arena, "findings_unit_127a_fixed.ms", ms_strbuild_span(&fixed127a)));
  ms_strbuild_free(&fixed127a);

  const char *src127b = "fn f(var m &Map[String, Int], k &String, a, b Int) Void {\n"
                        "\tm[k.clone()] = (m[k] - (a + b))\n"
                        "}\n";
  MsStrBuild fixed127b = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_127b.ms", src127b, "MSL127", &fixed127b));
  CHECK(has_substr(ms_strbuild_span(&fixed127b), "m[k] -= (a + b)"));
  CHECK(checks_cleanly(&arena, "findings_unit_127b_fixed.ms", ms_strbuild_span(&fixed127b)));
  ms_strbuild_free(&fixed127b);

  /* MSL121: var-receiver method mutation later in block must suppress rewriting var to immutable :=. */
  const char *src121 = "fn f(flag Bool) String {\n"
                       "\tvar s = \"a\"\n"
                       "\tif flag { s = \"b\" }\n"
                       "\ts.reserve(100)\n"
                       "\treturn s\n"
                       "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_121.ms", src121, "MSL121"));
  ms_arena_free(&arena);
}

static void test_lint_msl167_soundness(void) {
  MsArena arena = ms_arena_new();
  /* MSL167: List[Int] sorted().last() still offers .max(). */
  const char *src_int = "fn f(xs List[Int]) Int? {\n\treturn xs.sorted().last()\n}\n";
  MsStrBuild fixed_int = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_167_int.ms", src_int, "MSL167", &fixed_int));
  CHECK(has_substr(ms_strbuild_span(&fixed_int), "xs.max()"));
  CHECK(checks_cleanly(&arena, "findings_unit_167_int_fixed.ms", ms_strbuild_span(&fixed_int)));
  ms_strbuild_free(&fixed_int);

  /* MSL167: List[Float] sorted().last() must not rewrite to .max() (-0.0 vs +0.0 tie-break). */
  const char *src_flt = "fn f(xs List[Float]) Float? {\n\treturn xs.sorted().last()\n}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_167_flt.ms", src_flt, "MSL167"));

  /* MSL167: custom Comparable sorted().last() must not rewrite to .max() (last-wins vs first-wins). */
  const char *src_cmp = "type Item {\n\tkey Int\n\ttag String\n}\n\n"
                        "fn Item.compare(other &Item) Int {\n\treturn self.key.compare(other.key)\n}\n\n"
                        "fn f(xs List[Item]) Bool {\n\tx := xs.sorted().last()\n\treturn x != null\n}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_167_cmp.ms", src_cmp, "MSL167"));

  /* MSL167: List[&Item] has no .min()/.max() method, so sorted().first()/last() must not fire. */
  const char *src_ref = "type Item {\n\tkey Int\n}\n\n"
                        "fn Item.compare(other &Item) Int {\n\treturn self.key.compare(other.key)\n}\n\n"
                        "fn f(xs List[&Item]) Bool {\n"
                        "\ta := xs.sorted().first()\n"
                        "\tb := xs.sorted().last()\n"
                        "\treturn a != null and b != null\n"
                        "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_167_ref.ms", src_ref, "MSL167"));

  /* MSL167: mutating xs while borrowing sorted().first() must not rewrite to xs.min(). */
  const char *src_mut = "fn f(var xs &List[String]) String? {\n"
                        "\tm := xs.sorted().first()\n"
                        "\txs.append(\"z\")\n"
                        "\treturn if m != null { m.clone() } else { null }\n"
                        "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_167_mut.ms", src_mut, "MSL167"));

  /* MSL167: passing sorted().first() alongside a sibling var/move of xs must not rewrite to xs.min(). */
  const char *src_sib = "fn take_both(var xs &List[String], s &String?) Void {\n"
                        "\tif s != null { xs.append(s.clone()) }\n"
                        "}\n\n"
                        "fn f(var xs &List[String]) Void {\n"
                        "\ttake_both(xs, xs.sorted().first())\n"
                        "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_167_sib.ms", src_sib, "MSL167"));

  /* MSL166: side-effecting predicate must not rewrite filter().first() or filter().is_empty(). */
  const char *src_impure = "fn f(xs &List[Int]) Int {\n"
                           "\tvar seen = 0\n"
                           "\tvoid xs.filter(v => {\n\t\tseen += 1\n\t\treturn v > 1\n\t}).first()\n"
                           "\tvoid xs.filter(v => {\n\t\tseen += 1\n\t\treturn v > 2\n\t}).is_empty()\n"
                           "\treturn seen\n"
                           "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_166_impure.ms", src_impure, "MSL166"));

  /* MSL166: pure filter().first() without mutation still offers .find(). */
  const char *src_pure = "fn f(xs &List[Int]) Int {\n\treturn xs.filter(v => v > 1).first() or 0\n}\n";
  MsStrBuild fixed_pure = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "findings_unit_166_pure.ms", src_pure, "MSL166", &fixed_pure));
  CHECK(has_substr(ms_strbuild_span(&fixed_pure), "xs.find(v => v > 1)"));
  CHECK(checks_cleanly(&arena, "findings_unit_166_pure_fixed.ms", ms_strbuild_span(&fixed_pure)));
  ms_strbuild_free(&fixed_pure);

  /* MSL166: mutating xs while borrowing filter().first() must not rewrite to xs.find(). */
  const char *src_fmut = "fn f(var xs &List[String]) String? {\n"
                         "\tm := xs.filter(s => s.length() > 0).first()\n"
                         "\txs.append(\"z\")\n"
                         "\treturn if m != null { m.clone() } else { null }\n"
                         "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_166_mut.ms", src_fmut, "MSL166"));
  ms_arena_free(&arena);
}

static void test_round23_decl_header_and_lint_soundness(void) {
  MsArena arena = ms_arena_new();

  /* S5: expression-bodied `fn name(...) Ret => expr` header stops at `=>` without leaking the body. */
  const char *expr_fn = "export fn square(x Int, cb fn(Int) Int = v => v) Int => x * x\n";
  const MsSpan hdr = ms_declaration_header(&arena, ms_span_of_text(expr_fn), 10);
  CHECK(ms_span_is_text(hdr, "export fn square(x Int, cb fn(Int) Int = v => v) Int"));

  /* S6: MSL164 must not strip `.clone()` when it changes the type (e.g. List[&Item].clone() -> List[Item]). */
  const char *src164 = "type Item {\n\tname String\n}\n\n"
                       "fn take(xs &List[Item]) UInt => xs.length()\n\n"
                       "fn f(views &List[&Item]) UInt {\n"
                       "\treturn take(views.clone())\n"
                       "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_164_view_list.ms", src164, "MSL164"));

  /* S7: MSL169 must not hoist reserve: across match, bind RHS mutation, or `?` early return. */
  const char *src169_match = "fn f(var xs &List[Int], flag Bool) List[Int] {\n"
                             "\tvar out = List[Int]()\n"
                             "\tmatch flag {\n"
                             "\t\ttrue => xs.append(1)\n"
                             "\t\tfalse => void\n"
                             "\t}\n"
                             "\tfor x in xs {\n"
                             "\t\tout.append(x)\n"
                             "\t}\n"
                             "\treturn out\n"
                             "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_169_match.ms", src169_match, "MSL169"));

  const char *src169_bind = "fn grow(var xs &List[Int]) Int {\n"
                            "\txs.append(1)\n"
                            "\treturn 1\n"
                            "}\n\n"
                            "fn f(var xs &List[Int]) List[Int] {\n"
                            "\tvar out = List[Int]()\n"
                            "\tn := grow(xs)\n"
                            "\tfor x in xs {\n"
                            "\t\tout.append(x + n)\n"
                            "\t}\n"
                            "\treturn out\n"
                            "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_169_bind.ms", src169_bind, "MSL169"));

  const char *src169_try = "fn check(n UInt) Void! => ok(void)\n\n"
                           "fn f(xs &List[Int]) List[Int]! {\n"
                           "\tvar out = List[Int]()\n"
                           "\tcheck(xs.length())?\n"
                           "\tfor x in xs {\n"
                           "\t\tout.append(x)\n"
                           "\t}\n"
                           "\treturn ok(out)\n"
                           "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_169_try.ms", src169_try, "MSL169"));
  ms_arena_free(&arena);
}

static void test_round24_lint_and_fmt_soundness(void) {
  MsArena arena = ms_arena_new();

  /* T1: MSL169 must not emit a broken (reserve: b'z') auto-fix for byte-literal ranges. */
  const char *src169_byte = "fn f() List[Byte] {\n"
                            "\tvar out = List[Byte]()\n"
                            "\tfor b in 0..b'z' {\n"
                            "\t\tc := b\n"
                            "\t\tout.append(c)\n"
                            "\t}\n"
                            "\treturn out\n"
                            "}\n";
  MsStrBuild fixed169 = ms_strbuild_new();
  CHECK(!apply_single_fix(&arena, "findings_unit_169_byte.ms", src169_byte, "MSL169", &fixed169));
  ms_strbuild_free(&fixed169);

  /* T2: MSL127 and ms fmt must not rewrite m[k] = m[k] + 1 to m[k] += 1 for non-Clonable keys. */
  const char *src127_noclone = "type KeyView {\n"
                               "\ts &String\n"
                               "}\n"
                               "\n"
                               "fn KeyView.equals(other &KeyView) Bool => self.s == other.s\n"
                               "\n"
                               "fn KeyView.hash() Int => self.s.hash()\n"
                               "\n"
                               "fn bump(var m &Map[KeyView, Int], k KeyView) Void {\n"
                               "\tm[k] = m[k] + 1\n"
                               "}\n";
  CHECK(!has_lint_code(&arena, "findings_unit_127_noclone.ms", src127_noclone, "MSL127"));
  MsStrBuild fmt_out = ms_strbuild_new();
  MsDiag fmt_err = {0};
  CHECK(ms_format(&arena, ms_span_of_text(src127_noclone), &fmt_out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&fmt_out), ms_span_of_text(src127_noclone)));
  ms_strbuild_free(&fmt_out);

  /* T3: ms fmt must not corrupt function types with adjacent `hold &T`, `var &T`, or `move fn(...)` params. */
  const char *src_fn_hold = "fn pick(f fn(hold &String, hold &String) &String) Void {\n"
                            "\treturn\n"
                            "}\n";
  fmt_out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_fn_hold), &fmt_out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&fmt_out), ms_span_of_text(src_fn_hold)));
  ms_strbuild_free(&fmt_out);

  const char *src_fn_move = "fn run(f fn(move fn() Void, move fn() Void) Void) Void {\n"
                            "\treturn\n"
                            "}\n";
  fmt_out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_fn_move), &fmt_out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&fmt_out), ms_span_of_text(src_fn_move)));
  ms_strbuild_free(&fmt_out);

  const char *src_fn_var = "fn mut2(f fn(var &String, var &String) Void) Void {\n"
                           "\treturn\n"
                           "}\n";
  fmt_out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_fn_var), &fmt_out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&fmt_out), ms_span_of_text(src_fn_var)));
  ms_strbuild_free(&fmt_out);

  const char *src_lambda_in = "fn sub() fn(Int, Int) Int => fn(left Int, right Int) Int => left - right\n";
  const char *src_lambda_want = "fn sub() fn(Int, Int) Int => fn(left, right Int) Int => left - right\n";
  fmt_out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_lambda_in), &fmt_out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&fmt_out), ms_span_of_text(src_lambda_want)));
  ms_strbuild_free(&fmt_out);

  ms_arena_free(&arena);
}

static void test_round25_fmt_soundness(void) {
  MsArena arena = ms_arena_new();
  MsDiag fmt_err = {0};

  /* T1: fmt_group_names must not merge an un-modified param into a modified group (var/hold/move/var hold). */
  const char *const keep_mods[] = {
      "fn f(var a, b &Int, c &Int) Void {\n\treturn\n}\n",
      "fn f(hold a, b &String, c &String) &String {\n\treturn a\n}\n",
      "fn f(move a, b fn() Void, c fn() Void) Void {\n\treturn\n}\n",
      "fn f(var hold a, b &String, c &String) &String {\n\treturn a\n}\n",
  };
  for (size_t i = 0; i < sizeof keep_mods / sizeof keep_mods[0]; i++) {
    MsStrBuild out = ms_strbuild_new();
    CHECK(ms_format(&arena, ms_span_of_text(keep_mods[i]), &out, &fmt_err));
    CHECK(ms_span_equal(ms_strbuild_span(&out), ms_span_of_text(keep_mods[i])));
    ms_strbuild_free(&out);
  }
  const char *src_var_merge_in = "fn f(var a, b &Int, var c &Int) Void {\n\treturn\n}\n";
  const char *src_var_merge_want = "fn f(var a, b, c &Int) Void {\n\treturn\n}\n";
  MsStrBuild out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_var_merge_in), &out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&out), ms_span_of_text(src_var_merge_want)));
  ms_strbuild_free(&out);

  /* T2: fmt_group_names must not corrupt anonymous function types with `var hold &T` or `hold fn(...)`. */
  const char *src_fn_types = "type Hooks {\n"
                             "\ta fn(var hold &String, var hold &String) &String\n"
                             "\tb fn(hold fn() Void, hold fn() Void) Void\n"
                             "}\n";
  out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_fn_types), &out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&out), ms_span_of_text(src_fn_types)));
  ms_strbuild_free(&out);

  const char *src_lambda_ret_fn_in = "fn mk(a Int, b Int) fn(var hold &String, var hold &String) &String => fn(var hold x &String, var hold y &String) &String => x\n";
  const char *src_lambda_ret_fn_want = "fn mk(\n"
                                       "\ta, b Int\n"
                                       ") fn(var hold &String, var hold &String) &String => fn(var hold x, y &String) &String => x\n";
  out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_lambda_ret_fn_in), &out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&out), ms_span_of_text(src_lambda_ret_fn_want)));
  ms_strbuild_free(&out);

  /* T3: fmt_compact must skip non-plain-chain field targets without disabling compaction of other statements. */
  const char *src_compact_in = "type Box {\n"
                               "\tcount Int\n"
                               "}\n"
                               "\n"
                               "fn idx() UInt => 0\n"
                               "\n"
                               "fn demo() Void {\n"
                               "\tvar xs = [Box(count: 0)]\n"
                               "\txs[idx()].count = xs[idx()].count + 1\n"
                               "\n"
                               "\tvar x = 0\n"
                               "\tx = x + 1\n"
                               "}\n";
  const char *src_compact_want = "type Box {\n"
                                 "\tcount Int\n"
                                 "}\n"
                                 "\n"
                                 "fn idx() UInt => 0\n"
                                 "\n"
                                 "fn demo() Void {\n"
                                 "\tvar xs = [Box(count: 0)]\n"
                                 "\txs[idx()].count = xs[idx()].count + 1\n"
                                 "\n"
                                 "\tvar x = 0\n"
                                 "\tx += 1\n"
                                 "}\n";
  out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_compact_in), &out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&out), ms_span_of_text(src_compact_want)));
  ms_strbuild_free(&out);

  ms_arena_free(&arena);
}

static void test_round26_tooling_soundness(void) {
  MsArena arena = ms_arena_new();
  MsDiag fmt_err = {0};

  /* T1: return-type fn(...) with hold &T? / move fn() Void must not be misclassified as a lambda by is_anon_fn_type. */
  const char *src_ret_fn =
      "fn make() fn(hold &String?, hold &String?) &String {\n"
      "\treturn fn(hold a, b &String?) &String => a or \"\"\n"
      "}\n"
      "\n"
      "fn move_ret() fn(move fn() Void, move fn() Void) Void {\n"
      "\treturn fn(a, b fn() Void) Void {\n"
      "\t\ta()\n"
      "\t\tb()\n"
      "\t}\n"
      "}\n";
  MsStrBuild out = ms_strbuild_new();
  CHECK(ms_format(&arena, ms_span_of_text(src_ret_fn), &out, &fmt_err));
  CHECK(ms_span_equal(ms_strbuild_span(&out), ms_span_of_text(src_ret_fn)));
  ms_strbuild_free(&out);

  /* T2: contract match type patterns (Circle(c), Box[Foo](b)) and generic enum arm type args (Opt[Foo].Some(x))
   * must not trigger false-positive MSL102, and generic contract match arms must emit occurrences for Box. */
  const char *dep_src =
      "export interface Shape {\n"
      "\tfn area() Int\n"
      "}\n"
      "export type Circle {\n"
      "\tradius Int\n"
      "}\n"
      "fn Circle.area() Int => self.radius\n"
      "export type Foo {\n"
      "\tn Int\n"
      "}\n"
      "export type Box[T] {\n"
      "\titem T\n"
      "}\n"
      "fn Box[T].area() Int => 1\n"
      "export enum Opt[T] {\n"
      "\tSome(val T)\n"
      "\tNone\n"
      "}\n";
  const char *main_src =
      "import Box, Circle, Foo, Opt, Shape from \"./r26_t2_shapes.ms\"\n"
      "fn check(s Shape, o Opt[Foo]) Int {\n"
      "\ta := match s {\n"
      "\t\tCircle(c) => c.radius\n"
      "\t\tBox[Foo](b) => b.item.n\n"
      "\t\t_ => 0\n"
      "\t}\n"
      "\tb := match o {\n"
      "\t\tOpt[Foo].Some(x) => x.n\n"
      "\t\tOpt.None => 0\n"
      "\t}\n"
      "\treturn a + b\n"
      "}\n";
  MsString tmp = ms_temp_dir();
  MsStrBuild dep_path = ms_strbuild_new(), main_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("r26_t2_shapes.ms"), &dep_path);
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("r26_t2_main.ms"), &main_path);
  const MsOverlayFile ov_files[2] = {
      {.path = ms_strbuild_span(&dep_path), .text = ms_span_of_text(dep_src)},
      {.path = ms_strbuild_span(&main_path), .text = ms_span_of_text(main_src)},
  };
  const MsOverlay overlay = {.files = ov_files, .count = 2};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, ov_files[1].path, MS_INPUT_ANALYSIS, &opts) && checked.checked);
  if (checked.checked) {
    MsLintFindingList lint = {0};
    ms_lint_modules(&arena, &checked.program, &checked.graph.lint, &lint);
    bool found_102 = false;
    for (size_t i = 0; i < lint.len; i++) {
      if (ms_span_is_text(ms_span_of_text(lint.ptr[i].code), "MSL102")) found_102 = true;
    }
    CHECK(!found_102);
    ms_lint_finding_list_free(&lint);
    const MsOccurrences occ = ms_occurrence_index(&arena, &checked.program, NULL);
    size_t box_off = 0;
    CHECK(ms_span_find(ms_span_of_text(main_src), ms_span_of_text("Box[Foo](b)"), &box_off));
    uint32_t main_mod = UINT32_MAX;
    for (uint32_t m = 0; m < checked.program.user_modules; m++) {
      if (ms_span_equal(checked.program.modules.ptr[m].source, ms_span_of_text(main_src))) { main_mod = m; break; }
    }
    CHECK(main_mod != UINT32_MAX);
    const MsOccurrence *box_occ = main_mod != UINT32_MAX ? ms_occurrence_at(&checked.program, &occ, main_mod, box_off) : NULL;
    CHECK(box_occ != NULL && ms_span_is_text(box_occ->name, "Box"));
  }
  ms_checked_input_free(&checked);
  ms_strbuild_free(&dep_path);
  ms_strbuild_free(&main_path);
  ms_string_release(&tmp);

  /* T3: ms_signature_text preserves leading `&` on borrowed var/hold parameters. */
  const MsSpan p_var[2] = {ms_span_of_text("List[Int]"), ms_span_of_text("Int")};
  const MsSigTypes t_var = {.params = p_var, .count = 2, .result = ms_span_of_text("Void")};
  const MsSpan sig_var = ms_signature_text(&arena, ms_span_of_text("fn push[T](var xs &List[T], item T) Void"),
                                           ms_span_of_text("push"), &t_var);
  CHECK(ms_span_is_text(sig_var, "[T](var xs &List[Int], item Int) Void"));

  const MsSpan p_hold[2] = {ms_span_of_text("String"), ms_span_of_text("String")};
  const MsSigTypes t_hold = {.params = p_hold, .count = 2, .result = ms_span_of_text("String")};
  const MsSpan sig_hold = ms_signature_text(&arena, ms_span_of_text("fn pick[T](hold a &T, hold b &T) &T"),
                                            ms_span_of_text("pick"), &t_hold);
  CHECK(ms_span_is_text(sig_hold, "[T](hold a &String, hold b &String) &String"));

  ms_arena_free(&arena);
}

static void test_round27_decl_header_multiline(void) {
  MsArena arena = ms_arena_new();
  /* T1a: Multiline generic declaration with leading tabs/newlines and trailing comma preserves names and `&`. */
  const MsSpan p_ml[2] = {ms_span_of_text("List[Int]"), ms_span_of_text("Int")};
  const MsSigTypes t_ml = {.params = p_ml, .count = 2, .result = ms_span_of_text("Void")};
  const MsSpan sig_ml = ms_signature_text(
      &arena, ms_span_of_text("fn push_many[T](\n\tvar xs &List[T],\n\titem T,\n) Void"),
      ms_span_of_text("push_many"), &t_ml);
  CHECK(ms_span_is_text(sig_ml, "[T](\n\tvar xs &List[Int],\n\titem Int,\n) Void"));

  /* T1b: Multiline grouped modifier parameter does not replace bare param name with type and trims trailing newline. */
  const MsSpan p_grp[2] = {ms_span_of_text("String"), ms_span_of_text("String")};
  const MsSigTypes t_grp = {.params = p_grp, .count = 2, .result = ms_span_of_text("String")};
  const MsSpan sig_grp = ms_signature_text(
      &arena, ms_span_of_text("fn choose[T](\n\thold a, b &T\n) &T"),
      ms_span_of_text("choose"), &t_grp);
  CHECK(ms_span_is_text(sig_grp, "[T](\n\thold a, b &String\n) &String"));
  ms_arena_free(&arena);
}

static void test_round28_decl_header_comments(void) {
  MsArena arena = ms_arena_new();
  /* T1a: Line comment before a parameter must not delete the parameter name during generic substitution. */
  const MsSpan p_one[1] = {ms_span_of_text("Int")};
  const MsSigTypes t_one = {.params = p_one, .count = 1, .result = ms_span_of_text("Int")};
  const MsSpan sig_line = ms_signature_text(
      &arena, ms_span_of_text("fn id[T](\n\t// don't break, (or close)\n\tx T,\n) T"),
      ms_span_of_text("id"), &t_one);
  CHECK(has_substr(sig_line, "x Int"));
  CHECK(!has_substr(sig_line, "// Int"));

  /* T1b: Block comment with `{` inside header_end and trailing comment before default value. */
  const char *src_block =
      "fn pick[T](\n"
      "\t/* keep { braces } and ) parens */\n"
      "\tfirst T, // don't split, here\n"
      "\tfallback T = 0,\n"
      ") T {\n"
      "\treturn first\n"
      "}\n";
  size_t name_off = 0;
  CHECK(ms_span_find(ms_span_of_text(src_block), ms_span_of_text("pick"), &name_off));
  const MsSpan p_two[2] = {ms_span_of_text("Int"), ms_span_of_text("Int")};
  const MsSigTypes t_two = {.params = p_two, .count = 2, .result = ms_span_of_text("Int")};
  const MsSpan sig_block = ms_declaration_signature(&arena, ms_span_of_text(src_block), name_off, ms_span_of_text("pick"), &t_two);
  CHECK(has_substr(sig_block, "first Int"));
  CHECK(has_substr(sig_block, "fallback Int = 0"));
  CHECK(has_substr(sig_block, ") Int"));
  ms_arena_free(&arena);
}

static void test_round29_lint_partial_skim(void) {
  MsArena arena = ms_arena_new();
  /* MSL115: autofix emits valid `.wait()` method call instead of removed pipe syntax. */
  const char *src115a = "import promise from \"@std/concurrency/promise.ms\"\n"
                        "fn work() Int! { return ok(1) }\n"
                        "fn main() Void {\n\tpromise(work)\n}\n";
  MsStrBuild fix115a = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "r29_115a.ms", src115a, "MSL115", &fix115a));
  CHECK(has_substr(ms_strbuild_span(&fix115a), "void promise(work).wait()"));
  CHECK(!has_substr(ms_strbuild_span(&fix115a), "| .wait()"));
  CHECK(checks_cleanly(&arena, "r29_115a_ok.ms", ms_strbuild_span(&fix115a)));
  ms_strbuild_free(&fix115a);

  const char *src115b = "import promise from \"@std/concurrency/promise.ms\"\n"
                        "fn work() Int! { return ok(1) }\n"
                        "fn main() Void {\n\t_ := promise(work)\n}\n";
  MsStrBuild fix115b = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "r29_115b.ms", src115b, "MSL115", &fix115b));
  CHECK(has_substr(ms_strbuild_span(&fix115b), "_ := promise(work).wait()"));
  CHECK(checks_cleanly(&arena, "r29_115b_ok.ms", ms_strbuild_span(&fix115b)));
  ms_strbuild_free(&fix115b);

  /* MSL128: parenthesized trailing return balances parens without leaving a stray `)`. */
  const char *src128 = "fn helper() Void { return }\nfn demo() Void {\n\thelper()\n\treturn (void)\n}\n";
  MsStrBuild fix128 = ms_strbuild_new();
  CHECK(apply_single_fix(&arena, "r29_128.ms", src128, "MSL128", &fix128));
  CHECK(!has_substr(ms_strbuild_span(&fix128), "return (void)"));
  CHECK(checks_cleanly(&arena, "r29_128_ok.ms", ms_strbuild_span(&fix128)));
  ms_strbuild_free(&fix128);

  /* Partial parser recovers typed top-level constants and receiver methods after a broken decl. */
  const char *src_part = "fn broken() Void {\n\tx := (\n\nMAX_ITEMS UInt := 100\n\n"
                         "type Point {\n\tvar x Int\n}\nfn Point.norm() Int {\n\treturn self.x\n}\n"
                         "fn var Point.reset() Void {\n\tself.x = 0\n}\n";
  MsNames names;
  ms_names_init(&names);
  MsModule mod = {0};
  MsDiag *diags = NULL;
  size_t ndiags = 0;
  (void)ms_parse_partial(&arena, &names, ms_span_of_text(src_part), &mod, &diags, &ndiags);
  bool saw_const = false, saw_norm = false, saw_reset = false;
  for (uint32_t i = 0; i < mod.ndecls; i++) {
    const MsDecl *d = mod.decls[i];
    if (d->kind == MS_D_IMPL) {
      for (uint32_t m = 0; m < d->u.impl.methods.len; m++) {
        const MsSpan s = ms_names_span(&names, d->u.impl.methods.ptr[m]->func.name);
        if (ms_span_is_text(s, "norm")) saw_norm = true;
        if (ms_span_is_text(s, "reset")) saw_reset = true;
      }
      continue;
    }
    MsName nm = 0;
    if (ms_decl_name(d, &nm) && ms_span_is_text(ms_names_span(&names, nm), "MAX_ITEMS")) saw_const = true;
  }
  CHECK(saw_const && saw_norm && saw_reset);
  ms_names_free(&names);

  /* ms_lex_skim preserves string/code parity after an invalid escape inside a single-line string. */
  const char *src_skim = "fn main() Void {\n\ts := \"hello \\q world\"\n\tx := \"ok\"\n}\n";
  MsSkimSpan *spans = NULL;
  const size_t nspans = ms_lex_skim(&arena, ms_span_of_text(src_skim), &spans);
  CHECK(nspans == 2);
  if (nspans == 2) {
    CHECK(spans[0].kind == MS_SKIM_TEXT && ms_span_is_text(ms_span_of((const uint8_t *)src_skim + spans[0].start, spans[0].end - spans[0].start), "\"hello \\q world\""));
    CHECK(spans[1].kind == MS_SKIM_TEXT && ms_span_is_text(ms_span_of((const uint8_t *)src_skim + spans[1].start, spans[1].end - spans[1].start), "\"ok\""));
  }
  /* MSL174: interpolated or concatenated SQL passed to @std/db/sqlite.ms methods. */
  CHECK(has_lint_code(&arena, "findings_unit_174_bad.ms",
                      "import open_memory from \"@std/db/sqlite.ms\"\n"
                      "fn f(id Int) Void! {\n\tdb := open_memory()?\n\tvoid db.query(f\"SELECT {id}\")?\n}\n",
                      "MSL174"));
  CHECK(has_lint_code(&arena, "findings_unit_174_cat.ms",
                      "import open_memory from \"@std/db/sqlite.ms\"\n"
                      "fn f(s &String) Void! {\n\tdb := open_memory()?\n\tdb.execute(\"DELETE \" + s)?\n}\n",
                      "MSL174"));
  CHECK(!has_lint_code(&arena, "findings_unit_174_ok.ms",
                       "import open_memory from \"@std/db/sqlite.ms\"\n"
                       "type Fake {\n\tx Int\n}\nfn Fake.query(sql &String) Void => void\n"
                       "fn f(id Int) Void! {\n\tdb := open_memory()?\n\tvoid db.query(\"SELECT ?\", [id])?\n\tFake(1).query(f\"{id}\")\n}\n",
                       "MSL174"));
  ms_arena_free(&arena);
}

int main(void) {
  test_empty_graph_does_not_sort_null();
  test_absolute_file_is_not_prefixed();
  test_relative_file_keeps_the_root();
  test_package_file_has_no_root();
  test_json_utf16_surrogates();
  test_format_inline_block_comments();
  test_lint_paren_fixes();
  test_lint_idiom_soundness();
  test_decl_header_quoted_defaults();
  test_json_string_invalid_utf8();
  test_lint_terse_soundness();
  test_lint_msl167_soundness();
  test_round23_decl_header_and_lint_soundness();
  test_round24_lint_and_fmt_soundness();
  test_round25_fmt_soundness();
  test_round26_tooling_soundness();
  test_round27_decl_header_multiline();
  test_round28_decl_header_comments();
  test_round29_lint_partial_skim();
  return failures == 0 ? 0 : 1;
}
