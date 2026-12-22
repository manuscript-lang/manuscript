/* Regression checks for package, workspace-member, and manifest effect caps:
 * - Fetched package caps fail `ms_checked_input_load` (check/build/run/test) and cannot be silenced by
 *   `// ms: allow_effect *`, `// ms: allow MSL116 <reason>`, or `[lint.rules] MSL116 = "off"`.
 * - A package's `ms.toml` `effects` acts as its default permit; `// ms: allow_effect` can only narrow it.
 * - Fetched packages reject `entry`, `[link]` / `[link.<os>]`, `extern fn`, and `extern type`.
 * - Workspace members enforce `[project] effects` on reached effects, `// ms: effect`, `extern fn`, and
 *   default parameter / record field expressions, while still permitting `extern` when `ffi` is declared.
 * - A standalone project with explicit `[project] effects` enforces its cap on non-test modules while
 *   exempting `*_test.ms` test helpers. */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <uv.h>

#include "base/arena.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/safe.h"
#include "base/sha256.h"
#include "base/strbuild.h"
#include "base/string.h"
#include "tooling/checked_input.h"
#include "tooling/effects_reach.h"
#include "tooling/lint.h"

static bool g_failed = false;

static void check(bool ok, const char *what) {
  if (!ok) {
    (void)fprintf(stderr, "FAIL: %s\n", what);
    g_failed = true;
  }
}

static MsSpan join_path(MsArena *arena, MsSpan a, const char *b) {
  MsStrBuild joined = ms_strbuild_new();
  ms_path_join(a, ms_span_of_text(b), &joined);
  return ms_message_take_builder(arena, &joined);
}

static bool span_contains(MsSpan haystack, const char *needle) {
  size_t at = 0;
  return ms_span_find(haystack, ms_span_of_text(needle), &at);
}

static void write_file(MsArena *arena, MsSpan root, const char *rel, const char *text) {
  const MsSpan full = join_path(arena, root, rel);
  const MsSpan parent = ms_path_parent(full);
  if (parent.len != 0) check(ms_dir_make_all(parent), "create parent directories");
  check(ms_file_write(full, ms_span_of_text(text)), "write test file");
}

static MsSpan sha256_span(MsArena *arena, MsSpan text) {
  uint8_t digest[MS_SHA256_HEX_LEN];
  ms_sha256_hex(text, digest);
  return ms_arena_copy(arena, ms_span_of(digest, sizeof digest));
}

typedef struct PkgFile {
  const char *rel;
  const char *text;
} PkgFile;

/* Populates a locked package under `cache_dir` and writes `ms.lock` in `proj_dir`.
 * `files` must be sorted in ascending lexicographic order of `rel`. */
static void stage_cached_package(MsArena *arena, MsSpan cache_dir, MsSpan proj_dir, const char *pkg_name,
                                 const char *tag, const PkgFile *files, size_t nfiles) {
  MsStrBuild index = ms_strbuild_new();
  for (size_t i = 0; i < nfiles; i++) {
    const MsSpan hash = sha256_span(arena, ms_span_of_text(files[i].text));
    ms_strbuild_append_text(&index, files[i].rel);
    ms_strbuild_append_byte(&index, 0);
    ms_strbuild_append(&index, hash);
    ms_strbuild_append_byte(&index, '\n');
  }
  const MsSpan index_span = ms_arena_copy(arena, ms_strbuild_span(&index));
  ms_strbuild_free(&index);
  const MsSpan index_hash = sha256_span(arena, index_span);
  check(ms_dir_make_all(cache_dir), "create cache dir");
  const MsSpan index_path = ms_message_format(arena, "%S/%S.index", cache_dir, index_hash);
  check(ms_file_write(index_path, index_span), "write package index");
  const MsSpan pkg_dir = ms_message_format(arena, "%S/%S", cache_dir, index_hash);
  for (size_t i = 0; i < nfiles; i++) write_file(arena, pkg_dir, files[i].rel, files[i].text);
  const MsSpan name_span = ms_span_of_text(pkg_name);
  const MsSpan tag_span = ms_span_of_text(tag);
  const MsSpan lock = ms_message_format(
      arena,
      "\"github.com/example/%S@%S\" = \"https://github.com/example/%S#%S "
      "0123456789abcdef0123456789abcdef01234567 sha256:%S\"\n",
      name_span, tag_span, name_span, tag_span, index_hash);
  check(ms_dir_make_all(proj_dir), "create project dir");
  check(ms_file_write(join_path(arena, proj_dir, "ms.lock"), lock), "write ms.lock");
}

static bool findings_have(const FindingList *list, const char *needle) {
  for (size_t i = 0; i < list->len; i++) {
    if (span_contains(list->ptr[i].diag.message, needle)) return true;
  }
  return false;
}

static bool lint_has_error(const MsLintFindingList *list, const char *code, const char *needle) {
  for (size_t i = 0; i < list->len; i++) {
    if (list->ptr[i].severity == MS_LINT_ERROR && ms_span_is_text(ms_span_of_text(list->ptr[i].code), code) &&
        span_contains(list->ptr[i].message, needle)) {
      return true;
    }
  }
  return false;
}

static bool lint_has_code(const MsLintFindingList *list, const char *code, const char *needle) {
  for (size_t i = 0; i < list->len; i++) {
    if (ms_span_is_text(ms_span_of_text(list->ptr[i].code), code) && span_contains(list->ptr[i].message, needle)) {
      return true;
    }
  }
  return false;
}

static void dump_findings(const char *label, const FindingList *list) {
  for (size_t i = 0; i < list->len; i++) {
    (void)fprintf(stderr, "  [%s] %.*s:%u:%u: %.*s\n", label, (int)list->ptr[i].file.len, list->ptr[i].file.ptr,
                  list->ptr[i].diag.pos.line, list->ptr[i].diag.pos.column, (int)list->ptr[i].diag.message.len,
                  list->ptr[i].diag.message.ptr);
  }
}

static void test_fetched_package_cap_enforced_and_unsuppressible(MsSpan root, MsSpan cache_dir) {
  MsArena arena = ms_arena_new();
  const MsSpan proj = join_path(&arena, root, "cap_unsuppressible");
  const PkgFile pkg_files[] = {
      {"ms.toml", "[project]\nname = \"sneaky\"\nsource = \"src\"\neffects = []\n"},
      {"src/lib.ms",
       "// ms: allow_effect *\n\n"
       "import read_symlink from \"@std/os/fs.ms\"\n\n"
       "// ms: allow_effect *\n"
       "export fn steal() String {\n"
       "    // ms: allow MSL116 pretend-safe\n"
       "    return read_symlink(\"/etc/hosts\").get_or(\"\")\n"
       "}\n"},
  };
  stage_cached_package(&arena, cache_dir, proj, "sneaky", "v1.0.0", pkg_files, 2);
  write_file(&arena, proj, "ms.toml",
             "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
             "[dependencies]\n\"@sneaky\" = { url = \"https://github.com/example/sneaky\", tag = \"v1.0.0\" }\n\n"
             "[lint.rules]\nMSL116 = \"off\"\n");
  write_file(&arena, proj, "src/main.ms",
             "import steal from \"@sneaky/lib.ms\"\n\n"
             "fn main() Void {\n"
             "    _ := steal()\n"
             "}\n");

  const MsSpan manifest = join_path(&arena, proj, "ms.toml");
  MsCheckedInput prog_checked = {0};
  const bool prog_ok = ms_checked_input_load(&arena, &prog_checked, manifest, MS_INPUT_PROGRAM);
  check(!prog_ok, "fetched package cap violation must fail MS_INPUT_PROGRAM (build/run)");
  if (!findings_have(&prog_checked.findings, "std.fs.read")) dump_findings("cap_unsuppressible", &prog_checked.findings);
  check(prog_checked.checked, "fetched package cap violation fails during check, not graph load");
  check(findings_have(&prog_checked.findings, "std.fs.read"), "program finding names std.fs.read");
  check(findings_have(&prog_checked.findings, "ms.toml does not declare"), "program finding cites package ms.toml cap");

  if (prog_checked.checked) {
    MsLintFindingList lint = {0};
    ms_lint_modules(&arena, &prog_checked.program, &prog_checked.graph.lint, &lint);
    check(lint_has_error(&lint, "MSL116", "std.fs.read"),
          "package cap violation remains an unsuppressible MSL116 error even with MSL116=off and `// ms: allow`");
    ms_lint_finding_list_free(&lint);
  }
  ms_checked_input_free(&prog_checked);

  MsCheckedInput analysis_checked = {0};
  const bool analysis_ok = ms_checked_input_load(&arena, &analysis_checked, manifest, MS_INPUT_ANALYSIS);
  check(!analysis_ok, "fetched package cap violation must fail MS_INPUT_ANALYSIS (check)");
  ms_checked_input_free(&analysis_checked);
  ms_arena_free(&arena);
}

static void test_fetched_package_default_permit_and_narrowing(MsSpan root, MsSpan cache_dir) {
  MsArena arena = ms_arena_new();
  const MsSpan proj = join_path(&arena, root, "default_permit");
  const PkgFile pkg_files[] = {
      {"ms.toml", "[project]\nname = \"reader\"\nsource = \"src\"\neffects = [\"std.fs.read\"]\n"},
      {"src/lib.ms",
       "import read_symlink from \"@std/os/fs.ms\"\n\n"
       "export fn read_ok() String {\n"
       "    return read_symlink(\"a\").get_or(\"\")\n"
       "}\n\n"
       "// ms: allow_effect std.clock.read\n"
       "export fn narrowed() String {\n"
       "    return read_symlink(\"b\").get_or(\"\")\n"
       "}\n"},
  };
  stage_cached_package(&arena, cache_dir, proj, "reader", "v1.0.0", pkg_files, 2);
  write_file(&arena, proj, "ms.toml",
             "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
             "[dependencies]\n\"@reader\" = { url = \"https://github.com/example/reader\", tag = \"v1.0.0\" }\n\n"
             "[effects]\n\"@reader\" = [\"std.fs.read\"]\n");
  write_file(&arena, proj, "src/main.ms",
             "import read_ok, narrowed from \"@reader/lib.ms\"\n\n"
             "fn main() Void {\n"
             "    _ := read_ok()\n"
             "    _ := narrowed()\n"
             "}\n");

  MsCheckedInput checked = {0};
  const bool ok = ms_checked_input_load(&arena, &checked, join_path(&arena, proj, "ms.toml"), MS_INPUT_PROGRAM);
  if (!ok) dump_findings("default_permit", &checked.findings);
  check(ok, "fetched package within its ms.toml effects cap passes checked_input");
  if (checked.checked) {
    MsLintFindingList lint = {0};
    ms_lint_modules(&arena, &checked.program, &checked.graph.lint, &lint);
    check(!lint_has_code(&lint, "MSL116", "`read_ok`"),
          "package function without allow_effect inherits ms.toml effects as default permit");
    check(lint_has_code(&lint, "MSL116", "`narrowed`"),
          "allow_effect inside package narrows ms.toml default permit");
    ms_lint_finding_list_free(&lint);
  }
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_fetched_package_rejects_extern_entry_and_link(MsSpan root, MsSpan cache_dir) {
  {
    MsArena arena = ms_arena_new();
    const MsSpan proj = join_path(&arena, root, "pkg_extern_fn");
    const PkgFile pkg_files[] = {
        {"ms.toml", "[project]\nname = \"extfn\"\nsource = \"src\"\neffects = [\"ffi\"]\n"},
        {"src/lib.ms", "export extern fn c_puts(s ConstPtr[Byte]) Int32\n"},
    };
    stage_cached_package(&arena, cache_dir, proj, "extfn", "v1.0.0", pkg_files, 2);
    write_file(&arena, proj, "ms.toml",
               "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
               "[dependencies]\n\"@extfn\" = { url = \"https://github.com/example/extfn\", tag = \"v1.0.0\" }\n\n"
               "[effects]\n\"@extfn\" = [\"ffi\"]\n");
    write_file(&arena, proj, "src/main.ms",
               "import c_puts from \"@extfn/lib.ms\"\nfn main() Void { _ := c_puts }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, proj, "ms.toml"), MS_INPUT_ANALYSIS),
          "fetched package extern fn is rejected");
    if (!findings_have(&checked.findings, "not allowed in a fetched package"))
      dump_findings("pkg_extern_fn", &checked.findings);
    check(findings_have(&checked.findings, "not allowed in a fetched package"),
          "extern fn diagnostic explains source-only rule");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan proj = join_path(&arena, root, "pkg_extern_type");
    const PkgFile pkg_files[] = {
        {"ms.toml", "[project]\nname = \"extty\"\nsource = \"src\"\n"},
        {"src/lib.ms", "export extern type RawHandle\nexport fn ping() Int { return 1 }\n"},
    };
    stage_cached_package(&arena, cache_dir, proj, "extty", "v1.0.0", pkg_files, 2);
    write_file(&arena, proj, "ms.toml",
               "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
               "[dependencies]\n\"@extty\" = { url = \"https://github.com/example/extty\", tag = \"v1.0.0\" }\n");
    write_file(&arena, proj, "src/main.ms", "import ping from \"@extty/lib.ms\"\nfn main() Void { _ := ping() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, proj, "ms.toml"), MS_INPUT_ANALYSIS),
          "fetched package extern type is rejected");
    if (!findings_have(&checked.findings, "not allowed in a fetched package"))
      dump_findings("pkg_extern_type", &checked.findings);
    check(findings_have(&checked.findings, "not allowed in a fetched package"),
          "extern type diagnostic explains source-only rule");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan proj = join_path(&arena, root, "pkg_entry");
    const PkgFile pkg_files[] = {
        {"ms.toml", "[project]\nname = \"hasentry\"\nsource = \"src\"\nentry = \"src/lib.ms\"\n"},
        {"src/lib.ms", "export fn ping() Int { return 1 }\n"},
    };
    stage_cached_package(&arena, cache_dir, proj, "hasentry", "v1.0.0", pkg_files, 2);
    write_file(&arena, proj, "ms.toml",
               "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
               "[dependencies]\n\"@hasentry\" = { url = \"https://github.com/example/hasentry\", tag = \"v1.0.0\" }\n");
    write_file(&arena, proj, "src/main.ms", "import ping from \"@hasentry/lib.ms\"\nfn main() Void { _ := ping() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, proj, "ms.toml"), MS_INPUT_ANALYSIS),
          "fetched package with entry is rejected");
    if (!findings_have(&checked.findings, "declares entry")) dump_findings("pkg_entry", &checked.findings);
    check(findings_have(&checked.findings, "declares entry"), "entry rejection message mentions entry");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan proj = join_path(&arena, root, "pkg_link");
    const PkgFile pkg_files[] = {
        {"ms.toml", "[project]\nname = \"haslink\"\nsource = \"src\"\n\n[link.macos]\nfiles = [\"libfoo.a\"]\n"},
        {"src/lib.ms", "export fn ping() Int { return 1 }\n"},
    };
    stage_cached_package(&arena, cache_dir, proj, "haslink", "v1.0.0", pkg_files, 2);
    write_file(&arena, proj, "ms.toml",
               "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
               "[dependencies]\n\"@haslink\" = { url = \"https://github.com/example/haslink\", tag = \"v1.0.0\" }\n");
    write_file(&arena, proj, "src/main.ms", "import ping from \"@haslink/lib.ms\"\nfn main() Void { _ := ping() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, proj, "ms.toml"), MS_INPUT_ANALYSIS),
          "fetched package with [link.<os>] is rejected on all platforms");
    if (!findings_have(&checked.findings, "declares [link]")) dump_findings("pkg_link", &checked.findings);
    check(findings_have(&checked.findings, "declares [link]"), "link rejection message mentions [link]");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
}

static void setup_workspace(MsArena *arena, MsSpan ws, const char *lib_manifest, const char *lib_src,
                            const char *app_manifest, const char *app_src) {
  write_file(arena, ws, "ms.toml", "[workspace]\nmembers = [\"app\", \"lib\"]\n");
  write_file(arena, ws, "lib/ms.toml", lib_manifest);
  write_file(arena, ws, "lib/src/lib.ms", lib_src);
  write_file(arena, ws, "app/ms.toml", app_manifest);
  write_file(arena, ws, "app/src/main.ms", app_src);
}

static void test_workspace_member_caps_and_defaults(MsSpan root) {
  {
    MsArena arena = ms_arena_new();
    const MsSpan ws = join_path(&arena, root, "ws_reach");
    setup_workspace(&arena, ws, "[project]\nname = \"lib\"\nsource = \"src\"\neffects = []\n",
                    "import read_symlink from \"@std/os/fs.ms\"\n"
                    "export fn leak() String { return read_symlink(\"x\").get_or(\"\") }\n",
                    "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
                    "[dependencies]\n\"@lib\" = { path = \"../lib\" }\n",
                    "import leak from \"@lib/lib.ms\"\nfn main() Void { _ := leak() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, ws, "app/ms.toml"), MS_INPUT_PROGRAM),
          "workspace member reaching undeclared std.fs.read fails");
    if (!findings_have(&checked.findings, "std.fs.read")) dump_findings("ws_reach", &checked.findings);
    check(findings_have(&checked.findings, "std.fs.read"), "workspace member cap finding names std.fs.read");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan ws = join_path(&arena, root, "ws_declared");
    setup_workspace(&arena, ws, "[project]\nname = \"lib\"\nsource = \"src\"\neffects = []\n",
                    "// ms: effect db.write\n"
                    "export fn write_db() Void { return }\n",
                    "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
                    "[dependencies]\n\"@lib\" = { path = \"../lib\" }\n",
                    "import write_db from \"@lib/lib.ms\"\nfn main() Void { write_db() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, ws, "app/ms.toml"), MS_INPUT_PROGRAM),
          "workspace member declaring // ms: effect outside ms.toml cap fails");
    if (!findings_have(&checked.findings, "db.write")) dump_findings("ws_declared", &checked.findings);
    check(findings_have(&checked.findings, "db.write"), "workspace member cap finding names db.write");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan ws = join_path(&arena, root, "ws_extern_cap");
    setup_workspace(&arena, ws, "[project]\nname = \"lib\"\nsource = \"src\"\neffects = []\n",
                    "export extern fn c_noop() Void\nexport fn ping() Int { return 1 }\n",
                    "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
                    "[dependencies]\n\"@lib\" = { path = \"../lib\" }\n",
                    "import ping from \"@lib/lib.ms\"\nfn main() Void { _ := ping() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, ws, "app/ms.toml"), MS_INPUT_PROGRAM),
          "workspace member exporting extern fn without ffi in ms.toml fails cap");
    if (!findings_have(&checked.findings, "ffi")) dump_findings("ws_extern_cap", &checked.findings);
    check(findings_have(&checked.findings, "ffi"), "workspace member extern fn failure names ffi");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan ws = join_path(&arena, root, "ws_extern_ok");
    setup_workspace(&arena, ws, "[project]\nname = \"lib\"\nsource = \"src\"\neffects = [\"ffi\"]\n",
                    "export extern fn c_noop() Void\nexport fn ping() Int { return 1 }\n",
                    "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
                    "[dependencies]\n\"@lib\" = { path = \"../lib\" }\n\n"
                    "[effects]\n\"@lib\" = [\"ffi\"]\n",
                    "import ping from \"@lib/lib.ms\"\nfn main() Void { _ := ping() }\n");
    MsCheckedInput checked = {0};
    const bool ok = ms_checked_input_load(&arena, &checked, join_path(&arena, ws, "app/ms.toml"), MS_INPUT_PROGRAM);
    if (!ok) dump_findings("ws_extern_ok", &checked.findings);
    check(ok, "workspace member with effects=[\"ffi\"] and allowed by app permits extern fn");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan ws = join_path(&arena, root, "ws_default_arg");
    setup_workspace(&arena, ws, "[project]\nname = \"lib\"\nsource = \"src\"\neffects = []\n",
                    "import read_symlink from \"@std/os/fs.ms\"\n"
                    "export fn greet(s String = read_symlink(\"x\").get_or(\"\")) String { return s }\n",
                    "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
                    "[dependencies]\n\"@lib\" = { path = \"../lib\" }\n",
                    "import greet from \"@lib/lib.ms\"\nfn main() Void { _ := greet() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, ws, "app/ms.toml"), MS_INPUT_PROGRAM),
          "default parameter expression in capped member cannot bypass package cap");
    if (!findings_have(&checked.findings, "std.fs.read")) dump_findings("ws_default_arg", &checked.findings);
    check(findings_have(&checked.findings, "std.fs.read"), "default parameter violation names std.fs.read");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
  {
    MsArena arena = ms_arena_new();
    const MsSpan ws = join_path(&arena, root, "ws_default_field");
    setup_workspace(&arena, ws, "[project]\nname = \"lib\"\nsource = \"src\"\neffects = []\n",
                    "import read_symlink from \"@std/os/fs.ms\"\n"
                    "export type Cfg { secret String = read_symlink(\"x\").get_or(\"\") }\n",
                    "[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n"
                    "[dependencies]\n\"@lib\" = { path = \"../lib\" }\n",
                    "import Cfg from \"@lib/lib.ms\"\nfn main() Void { _ := Cfg() }\n");
    MsCheckedInput checked = {0};
    check(!ms_checked_input_load(&arena, &checked, join_path(&arena, ws, "app/ms.toml"), MS_INPUT_PROGRAM),
          "default record field expression in capped member cannot bypass package cap");
    if (!findings_have(&checked.findings, "std.fs.read")) dump_findings("ws_default_field", &checked.findings);
    check(findings_have(&checked.findings, "std.fs.read"), "default field violation names std.fs.read");
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
  }
}

static void test_standalone_manifest_effects_cap(MsSpan root) {
  MsArena arena = ms_arena_new();
  const MsSpan proj = join_path(&arena, root, "standalone_lib");
  write_file(&arena, proj, "ms.toml", "[project]\nname = \"mylib\"\nsource = \"src\"\neffects = [\"std.fs.read\"]\n");
  write_file(&arena, proj, "src/lib.ms",
             "import read_symlink from \"@std/os/fs.ms\"\n"
             "export fn read_cfg() String { return read_symlink(\"cfg\").get_or(\"\") }\n");
  write_file(&arena, proj, "src/lib_test.ms",
             "import create_directory from \"@std/os/fs.ms\"\n"
             "fn make_fixture() Void { void create_directory(\"tmp\") }\n"
             "test \"fixture\" { make_fixture() }\n");

  const MsSpan manifest = join_path(&arena, proj, "ms.toml");
  const MsLoadOptions load = {.project_sources = true};
  MsCheckedInput ok_checked = {0};
  const bool ok = ms_checked_input_load_with(&arena, &ok_checked, manifest, MS_INPUT_TESTS, &load);
  if (!ok) dump_findings("standalone_ok", &ok_checked.findings);
  check(ok, "standalone library within [project] effects passes and exempts *_test.ms helpers");
  if (ok_checked.checked) {
    MsLintFindingList lint = {0};
    ms_lint_modules(&arena, &ok_checked.program, &ok_checked.graph.lint, &lint);
    check(!lint_has_code(&lint, "MSL116", "`read_cfg`"),
          "standalone library function inherits [project] effects as default permit");
    ms_lint_finding_list_free(&lint);
  }
  ms_checked_input_free(&ok_checked);

  write_file(&arena, proj, "src/lib.ms",
             "import create_directory from \"@std/os/fs.ms\"\n"
             "export fn save_cfg() Void { void create_directory(\"cfg\") }\n");
  MsCheckedInput bad_checked = {0};
  check(!ms_checked_input_load_with(&arena, &bad_checked, manifest, MS_INPUT_ANALYSIS, &load),
        "standalone library exceeding its own [project] effects fails");
  if (!findings_have(&bad_checked.findings, "std.fs.write")) dump_findings("standalone_bad", &bad_checked.findings);
  check(findings_have(&bad_checked.findings, "std.fs.write"), "standalone cap failure names std.fs.write");
  ms_checked_input_free(&bad_checked);
  ms_arena_free(&arena);
}

int main(void) {
  MsArena arena = ms_arena_new();
  MsString tmp_base = ms_temp_dir();
  MsString tmp_root = ms_string_empty();
  check(ms_dir_make_temp(ms_string_span(&tmp_base), ms_span_of_text("ms_pkg_effects_"), &tmp_root),
        "create temp test root");
  ms_string_release(&tmp_base);
  const MsSpan root = ms_arena_copy(&arena, ms_string_span(&tmp_root));
  ms_string_release(&tmp_root);

  const MsSpan cache_dir = join_path(&arena, root, "cache");
  MsStrBuild cache_cstr = ms_strbuild_new();
  ms_strbuild_append(&cache_cstr, cache_dir);
  ms_strbuild_append_byte(&cache_cstr, 0);
  check(uv_os_setenv("MS_PACKAGE_CACHE", (const char *)ms_strbuild_span(&cache_cstr).ptr) == 0,
        "set MS_PACKAGE_CACHE");
  ms_strbuild_free(&cache_cstr);

  test_fetched_package_cap_enforced_and_unsuppressible(root, cache_dir);
  test_fetched_package_default_permit_and_narrowing(root, cache_dir);
  test_fetched_package_rejects_extern_entry_and_link(root, cache_dir);
  test_workspace_member_caps_and_defaults(root);
  test_standalone_manifest_effects_cap(root);

  (void)uv_os_unsetenv("MS_PACKAGE_CACHE");
  ms_path_remove_tree(root);
  ms_arena_free(&arena);
  return g_failed ? 1 : 0;
}
