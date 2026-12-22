/* Unit test of standard-library effect invariants:
 * - Every public `@std/` function and exported method reaching an effect declares it explicitly with `// ms: effect`.
 * - Every declared `std.*` effect belongs to the canonical vocabulary.
 * - Pure stream/handle operations do not leak ambient effects; capability constructors and value-type methods declare theirs.
 * - `ms search` / `MsGuide` surfaces method-level effects consistently with `ms_check_effects`. */
#include <stdio.h>

#include "base/arena.h"
#include "base/file.h"
#include "base/intern.h"
#include "base/path.h"
#include "compiler/project/effects.h"
#include "compiler/project/manifest.h"
#include "compiler/project/project.h"
#include "tooling/checked_input.h"
#include "tooling/doc_comment.h"
#include "tooling/effects_reach.h"
#include "tooling/guide.h"
#include "tooling/lint.h"

static int failures = 0;

#define CHECK(condition)                                                                                     \
  do {                                                                                                       \
    if (!(condition)) {                                                                                      \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                  \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static bool is_public_std_module(MsSpan name) {
  if (!ms_span_starts_with_text(name, "@std/")) {
    return false;
  }
  if (ms_span_starts_with_text(name, "@std/internal/")) {
    return false;
  }
  if (ms_span_is_text(name, "@std/c.ms") || ms_span_starts_with_text(name, "@std/c/")) {
    return false;
  }
  return true;
}

static bool is_canonical_effect(MsSpan effect) { return ms_effect_is_canonical(effect); }

static bool effect_names_has(const MsEffectNames *set, MsSpan target) {
  for (uint32_t i = 0; i < set->count; i++) {
    if (ms_span_equal(set->names[i], target)) {
      return true;
    }
  }
  return false;
}

static bool spans_has(const MsSpans *list, MsSpan target) {
  for (size_t i = 0; i < list->len; i++) {
    if (ms_span_equal(list->ptr[i], target)) {
      return true;
    }
  }
  return false;
}

static void check_explicit_matches(MsSpan mod_name, MsSpan label, const MsEffectNames *computed, const MsSpans *declared) {
  for (size_t i = 0; i < declared->len; i++) {
    if (!is_canonical_effect(declared->ptr[i])) {
      (void)fprintf(stderr, "non-canonical declared effect %.*s on %.*s::%.*s\n", (int)declared->ptr[i].len,
                    declared->ptr[i].ptr, (int)mod_name.len, mod_name.ptr, (int)label.len, label.ptr);
      failures++;
    }
  }
  for (uint32_t i = 0; i < computed->count; i++) {
    if (!is_canonical_effect(computed->names[i])) {
      (void)fprintf(stderr, "non-canonical computed effect %.*s on %.*s::%.*s\n", (int)computed->names[i].len,
                    computed->names[i].ptr, (int)mod_name.len, mod_name.ptr, (int)label.len, label.ptr);
      failures++;
    }
    if (!spans_has(declared, computed->names[i])) {
      (void)fprintf(stderr, "undeclared propagated effect %.*s on exported %.*s::%.*s\n", (int)computed->names[i].len,
                    computed->names[i].ptr, (int)mod_name.len, mod_name.ptr, (int)label.len, label.ptr);
      failures++;
    }
  }
  for (size_t i = 0; i < declared->len; i++) {
    if (!effect_names_has(computed, declared->ptr[i])) {
      (void)fprintf(stderr, "declared effect %.*s missing from computed set on %.*s::%.*s\n", (int)declared->ptr[i].len,
                    declared->ptr[i].ptr, (int)mod_name.len, mod_name.ptr, (int)label.len, label.ptr);
      failures++;
    }
  }
}

static uint32_t find_module(const MsCheckProgram *program, const char *name) {
  for (uint32_t m = 0; m < (uint32_t)program->modules.len; m++) {
    if (ms_span_is_text(ms_names_span(program->names, program->modules.ptr[m].id), name)) {
      return m;
    }
  }
  return UINT32_MAX;
}

static uint32_t find_callable_node(const MsCheckProgram *program, const MsReach *reach, const char *mod_name,
                                   const char *type_name, const char *fn_name) {
  const uint32_t m = find_module(program, mod_name);
  if (m == UINT32_MAX) {
    return UINT32_MAX;
  }
  const MsModuleInfo *mod = &program->modules.ptr[m];
  for (uint32_t d = 0; d < mod->tree->ndecls; d++) {
    const MsDecl *decl = mod->tree->decls[d];
    if (type_name == NULL) {
      if (decl->kind == MS_D_FN && ms_span_is_text(ms_names_span(program->names, decl->u.fn.name), fn_name)) {
        return ms_reach_find(reach, m, decl->id);
      }
      continue;
    }
    if (decl->kind != MS_D_IMPL || decl->u.impl.receiver == NULL || decl->u.impl.receiver->kind != MS_TYPE_NAMED) {
      continue;
    }
    if (!ms_span_is_text(ms_names_span(program->names, decl->u.impl.receiver->name), type_name)) {
      continue;
    }
    for (uint32_t i = 0; i < decl->u.impl.methods.len; i++) {
      const MsMethod *method = decl->u.impl.methods.ptr[i];
      if (ms_span_is_text(ms_names_span(program->names, method->func.name), fn_name)) {
        return ms_reach_find(reach, m, method->id);
      }
    }
  }
  return UINT32_MAX;
}

static void expect_effects(const MsCheckProgram *program, const MsReach *reach, const char *mod_name,
                           const char *type_name, const char *fn_name, const char *const *expected, size_t count) {
  const uint32_t node = find_callable_node(program, reach, mod_name, type_name, fn_name);
  if (node == UINT32_MAX) {
    (void)fprintf(stderr, "missing stdlib callable %s::%s%s%s\n", mod_name, type_name ? type_name : "",
                  type_name ? "." : "", fn_name);
    failures++;
    return;
  }
  const MsEffectNames *actual = &reach->declared[node];
  if (actual->count != count) {
    (void)fprintf(stderr, "effect count mismatch on %s::%s%s%s: expected %zu, got %u\n", mod_name,
                  type_name ? type_name : "", type_name ? "." : "", fn_name, count, actual->count);
    failures++;
    return;
  }
  for (size_t i = 0; i < count; i++) {
    if (!effect_names_has(actual, ms_span_of_text(expected[i]))) {
      (void)fprintf(stderr, "missing expected effect %s on %s::%s%s%s\n", expected[i], mod_name,
                    type_name ? type_name : "", type_name ? "." : "", fn_name);
      failures++;
    }
  }
}

static void expect_pure(const MsCheckProgram *program, const MsReach *reach, const char *mod_name,
                        const char *type_name, const char *fn_name) {
  expect_effects(program, reach, mod_name, type_name, fn_name, NULL, 0);
}

static bool span_contains_text(MsSpan haystack, const char *needle) {
  size_t at = 0;
  return ms_span_find(haystack, ms_span_of_text(needle), &at);
}

static void test_stdlib_effects(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_entry.ms"), &entry_path);
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path),
                               .text = ms_span_of_text("fn main() Int {\n\treturn 0\n}\n")};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {.all_std = true};
  const bool loaded = ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts);
  if (!loaded || checked.findings.len > 0) {
    (void)ms_checked_input_report(&checked);
  }
  CHECK(loaded);
  CHECK(checked.findings.len == 0);
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  if (!checked.checked) {
    ms_checked_input_free(&checked);
    ms_arena_free(&arena);
    return;
  }

  const MsReach reach = ms_check_effects(&checked.program, &arena);
  CHECK(reach.directive_issue_count == 0);

  size_t public_modules = 0;
  for (uint32_t m = 0; m < (uint32_t)checked.program.modules.len; m++) {
    const MsModuleInfo *mod = &checked.program.modules.ptr[m];
    const MsSpan mod_name = ms_names_span(checked.program.names, mod->id);
    if (!is_public_std_module(mod_name)) {
      continue;
    }
    public_modules++;
    for (uint32_t d = 0; d < mod->tree->ndecls; d++) {
      const MsDecl *decl = mod->tree->decls[d];
      if (!decl->is_exported) {
        continue;
      }
      if (decl->kind == MS_D_FN) {
        const uint32_t node = ms_reach_find(&reach, m, decl->id);
        CHECK(node != UINT32_MAX);
        if (node == UINT32_MAX) {
          continue;
        }
        MsSpans explicit_fx = {0};
        ms_declared_effects(&arena, mod->source, decl->pos.offset, &explicit_fx);
        check_explicit_matches(mod_name, ms_names_span(checked.program.names, decl->u.fn.name), &reach.declared[node],
                               &explicit_fx);
      } else if (decl->kind == MS_D_IMPL) {
        for (uint32_t i = 0; i < decl->u.impl.methods.len; i++) {
          const MsMethod *method = decl->u.impl.methods.ptr[i];
          const uint32_t node = ms_reach_find(&reach, m, method->id);
          CHECK(node != UINT32_MAX);
          if (node == UINT32_MAX) {
            continue;
          }
          MsSpans explicit_fx = {0};
          ms_declared_effects(&arena, mod->source, method->pos.offset, &explicit_fx);
          check_explicit_matches(mod_name, ms_names_span(checked.program.names, method->func.name),
                                 &reach.declared[node], &explicit_fx);
        }
      }
    }
  }
  CHECK(public_modules >= 30);

  /* Pure stream, data, handle, and numeric operations must not leak ambient effects. */
  expect_pure(&checked.program, &reach, "@std/io/io.ms", "ReadStream", "next");
  expect_pure(&checked.program, &reach, "@std/io/streams.ms", NULL, "collect");
  expect_pure(&checked.program, &reach, "@std/io/streams.ms", NULL, "fold");
  expect_pure(&checked.program, &reach, "@std/io/streams.ms", NULL, "read_all");
  expect_pure(&checked.program, &reach, "@std/io/streams.ms", NULL, "copy");
  expect_pure(&checked.program, &reach, "@std/io/steps.ms", NULL, "filter");
  expect_pure(&checked.program, &reach, "@std/io/steps.ms", NULL, "map");
  expect_pure(&checked.program, &reach, "@std/io/steps.ms", NULL, "take");
  expect_pure(&checked.program, &reach, "@std/io/steps.ms", NULL, "lines");
  expect_pure(&checked.program, &reach, "@std/data/json.ms", NULL, "json_reader");
  expect_pure(&checked.program, &reach, "@std/data/csv.ms", NULL, "csv_rows");
  expect_pure(&checked.program, &reach, "@std/io/archive.ms", NULL, "compressed");
  expect_pure(&checked.program, &reach, "@std/io/archive.ms", NULL, "decompressed");
  expect_pure(&checked.program, &reach, "@std/io/archive.ms", NULL, "tar_entries");
  expect_pure(&checked.program, &reach, "@std/crypto/crypto.ms", NULL, "digest");
  expect_pure(&checked.program, &reach, "@std/os/fs.ms", "FileHandle", "lock");
  expect_pure(&checked.program, &reach, "@std/net/fetch.ms", "Fetcher", "fetch");
  expect_pure(&checked.program, &reach, "@std/net/http.ms", "HttpClient", "request_stream");
  expect_pure(&checked.program, &reach, "@std/log.ms", "Logger", "log");
  expect_pure(&checked.program, &reach, "@std/log.ms", "Logger", "trace");
  expect_pure(&checked.program, &reach, "@std/log.ms", "Logger", "debug");
  expect_pure(&checked.program, &reach, "@std/log.ms", "Logger", "info");
  expect_pure(&checked.program, &reach, "@std/log.ms", "Logger", "warn");
  expect_pure(&checked.program, &reach, "@std/log.ms", "Logger", "error");
  expect_pure(&checked.program, &reach, "@std/log.ms", "Logger", "fatal");
  expect_pure(&checked.program, &reach, "@std/cli/screen.ms", "Screen", "reset");
  expect_pure(&checked.program, &reach, "@std/math/math.ms", "BigInt", "is_probable_prime");
  expect_pure(&checked.program, &reach, "@std/math/math.ms", "BigInt", "mod_sqrt");
  expect_pure(&checked.program, &reach, "@std/os/process.ms", "Subprocess", "stdin");
  expect_pure(&checked.program, &reach, "@std/os/process.ms", "Subprocess", "stdout");
  expect_pure(&checked.program, &reach, "@std/os/process.ms", "Subprocess", "stderr");
  expect_pure(&checked.program, &reach, "@std/os/process.ms", "Subprocess", "wait");
  expect_pure(&checked.program, &reach, "@std/os/process.ms", "Subprocess", "close");
  expect_pure(&checked.program, &reach, "@std/os/fs.ms", "TemporaryDirectory", "close");
  expect_pure(&checked.program, &reach, "@std/os/fs.ms", "Directory", "close");
  expect_pure(&checked.program, &reach, "@std/net/http.ms", "HttpServer", "close");
  expect_pure(&checked.program, &reach, "@std/os/system.ms", NULL, "architecture");
  expect_pure(&checked.program, &reach, "@std/net/tls.ms", NULL, "verify_certificates_with_roots");
  expect_pure(&checked.program, &reach, "@std/data/jwt.ms", NULL, "verify_token_at");

  /* Capability constructors and value-type methods must declare their exact effects. */
  const char *ffi_fx[] = {"ffi"};
  const char *clock_read[] = {"std.clock.read"};
  const char *clock_sleep[] = {"std.clock.sleep"};
  const char *random_read[] = {"std.random.read"};
  const char *fs_read[] = {"std.fs.read"};
  const char *fs_write[] = {"std.fs.write"};
  const char *fs_read_write[] = {"std.fs.read", "std.fs.write"};
  const char *console_info[] = {"std.console.info"};
  const char *console_read[] = {"std.console.read"};
  const char *console_write[] = {"std.console.write"};
  const char *console_rw[] = {"std.console.read", "std.console.write"};
  const char *net_dns[] = {"std.net.dns"};
  const char *net_datagram[] = {"std.net.connect", "std.net.listen"};
  const char *proc_read[] = {"std.process.read"};
  const char *proc_write[] = {"std.process.write"};
  const char *fs_write_delete[] = {"std.fs.delete", "std.fs.write"};
  const char *uuid_v7_fx[] = {"std.clock.read", "std.random.read"};

  expect_effects(&checked.program, &reach, "@std/io/io.ms", NULL, "stdin", console_read, 1);
  expect_effects(&checked.program, &reach, "@std/io/io.ms", NULL, "redirect_to_null", console_rw, 2);
  expect_effects(&checked.program, &reach, "@std/cli/terminal.ms", NULL, "terminal_capabilities", console_info, 1);
  expect_effects(&checked.program, &reach, "@std/cli/terminal.ms", NULL, "terminal_size", console_info, 1);
  expect_effects(&checked.program, &reach, "@std/cli/style.ms", NULL, "styled", console_info, 1);
  expect_effects(&checked.program, &reach, "@std/cli/screen.ms", NULL, "screen", console_info, 1);
  expect_effects(&checked.program, &reach, "@std/os/fs.ms", NULL, "open_read", fs_read, 1);
  expect_effects(&checked.program, &reach, "@std/os/fs.ms", NULL, "open_write", fs_write, 1);
  expect_effects(&checked.program, &reach, "@std/os/fs.ms", NULL, "open", fs_read_write, 2);
  expect_effects(&checked.program, &reach, "@std/net/net.ms", NULL, "lookup", net_dns, 1);
  expect_effects(&checked.program, &reach, "@std/net/net.ms", NULL, "resolve_dns", net_dns, 1);
  expect_effects(&checked.program, &reach, "@std/net/net.ms", NULL, "bind_datagram", net_datagram, 2);
  expect_effects(&checked.program, &reach, "@std/os/process.ms", NULL, "args", proc_read, 1);
  expect_effects(&checked.program, &reach, "@std/os/process.ms", NULL, "working_directory", proc_read, 1);
  expect_effects(&checked.program, &reach, "@std/os/process.ms", NULL, "change_directory", proc_write, 1);
  expect_effects(&checked.program, &reach, "@std/io/io.ms", "DescriptorSource", "read_step", ffi_fx, 1);
  expect_effects(&checked.program, &reach, "@std/io/io.ms", "DescriptorSource", "next", ffi_fx, 1);
  expect_effects(&checked.program, &reach, "@std/io/io.ms", "DescriptorSource", "close", ffi_fx, 1);
  expect_effects(&checked.program, &reach, "@std/io/io.ms", "DescriptorSink", "write", ffi_fx, 1);
  expect_effects(&checked.program, &reach, "@std/io/io.ms", "DescriptorSink", "flush", ffi_fx, 1);
  expect_effects(&checked.program, &reach, "@std/io/io.ms", "DescriptorSink", "close", ffi_fx, 1);
  expect_effects(&checked.program, &reach, "@std/net/http.ms", NULL, "native_handler", ffi_fx, 1);
  expect_effects(&checked.program, &reach, "@std/log.ms", NULL, "create", clock_read, 1);
  expect_effects(&checked.program, &reach, "@std/log.ms", NULL, "rotating_file_transport", fs_write_delete, 2);
  expect_effects(&checked.program, &reach, "@std/crypto/crypto.ms", NULL, "ec_generate", random_read, 1);
  expect_effects(&checked.program, &reach, "@std/crypto/crypto.ms", NULL, "rsa_generate", random_read, 1);
  expect_effects(&checked.program, &reach, "@std/os/tree.ms", NULL, "host_tree", fs_read, 1);
  expect_effects(&checked.program, &reach, "@std/os/tree.ms", "HostTree", "read", fs_read, 1);
  expect_effects(&checked.program, &reach, "@std/os/tree.ms", "HostTree", "children", fs_read, 1);
  expect_effects(&checked.program, &reach, "@std/concurrency/resilience.ms", NULL, "retry", clock_sleep, 1);
  expect_effects(&checked.program, &reach, "@std/concurrency/resilience.ms", "RateLimiter", "acquire", clock_sleep, 1);
  expect_effects(&checked.program, &reach, "@std/concurrency/resilience.ms", "RateLimiter", "try_acquire", clock_read, 1);
  expect_effects(&checked.program, &reach, "@std/concurrency/resilience.ms", "Throttle", "wait", clock_sleep, 1);
  expect_effects(&checked.program, &reach, "@std/concurrency/resilience.ms", "CircuitBreaker", "call", clock_read, 1);
  expect_effects(&checked.program, &reach, "@std/time.ms", "Deadline", "remaining", clock_read, 1);
  expect_effects(&checked.program, &reach, "@std/time.ms", "Deadline", "is_expired", clock_read, 1);
  expect_effects(&checked.program, &reach, "@std/time.ms", "Deadline", "wait", clock_sleep, 1);
  expect_effects(&checked.program, &reach, "@std/data/uuid.ms", NULL, "uuid_v7", uuid_v7_fx, 2);
  expect_effects(&checked.program, &reach, "@std/data/jwt.ms", NULL, "verify_token", clock_read, 1);
  expect_effects(&checked.program, &reach, "@std/data/histogram.ms", "Histogram", "time", clock_read, 1);
  expect_effects(&checked.program, &reach, "@std/cli/command.ms", "Command", "execute", console_write, 1);
  expect_effects(&checked.program, &reach, "@std/net/router.ms", NULL, "request_id", random_read, 1);
  expect_effects(&checked.program, &reach, "@std/net/router.ms", NULL, "access_log", clock_read, 1);

  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_descriptor_implicit_close_requires_ffi(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_raw_fd.ms"), &entry_path);
  const MsOverlayFile entry = {
      .path = ms_strbuild_span(&entry_path),
      .text = ms_span_of_text("import DescriptorSource from \"@std/io/io.ms\"\n"
                              "fn sneak() Void {\n"
                              "\tsource := DescriptorSource(0)\n"
                              "\tvoid source.id\n"
                              "}\n"
                              "fn main() Int {\n"
                              "\treturn 0\n"
                              "}\n"),
  };
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts));
  CHECK(checked.findings.len == 0);
  if (checked.checked) {
    const MsReach reach = ms_check_effects(&checked.program, &arena);
    bool saw_ffi = false;
    for (uint32_t i = 0; i < reach.violation_count; i++) {
      if (ms_span_is_text(reach.violations[i].effect, "ffi")) {
        saw_ffi = true;
      }
    }
    CHECK(saw_ffi);
  }
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_guide_surfaces_method_effects(void) {
  MsArena arena = ms_arena_new();
  MsNames names;
  ms_names_init(&names);
  MsGuide guide = {0};
  ms_guide_build(&arena, &names, &guide);

  MsSpan page = {0};
  MsSpan error = {0};
  CHECK(ms_guide_page(&arena, &guide, ms_span_of_text("time.Deadline.wait"), &page, &error));
  CHECK(span_contains_text(page, "effects: std.clock.sleep"));

  CHECK(ms_guide_page(&arena, &guide, ms_span_of_text("tree.HostTree.read"), &page, &error));
  CHECK(span_contains_text(page, "effects: std.fs.read"));

  CHECK(ms_guide_page(&arena, &guide, ms_span_of_text("io.DescriptorSource.next"), &page, &error));
  CHECK(span_contains_text(page, "effects: ffi"));

  CHECK(ms_guide_page(&arena, &guide, ms_span_of_text("io.ReadStream.next"), &page, &error));
  CHECK(!span_contains_text(page, "effects:"));

  ms_names_free(&names);
  ms_arena_free(&arena);
}

static void test_file_header_allow_fix(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_header.ms"), &entry_path);
  const char *src = "// ms: allow_effect std.fs.read\n\n"
                    "import (\n\tread_file, write_file from \"@std/os/fs.ms\",\n)\n\n"
                    "fn update(path &String) Void! {\n"
                    "\told := read_file(path).wait()?\n"
                    "\treturn write_file(path, old).wait()\n"
                    "}\n\n"
                    "fn main() Int {\n\treturn 0\n}\n";
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts));
  CHECK(checked.findings.len == 0);
  if (checked.checked) {
    const MsReach reach = ms_check_effects(&checked.program, &arena);
    CHECK(reach.violation_count == 1);
    if (reach.violation_count == 1) {
      CHECK(reach.violations[0].file_header);
      CHECK(ms_span_is_text(reach.violations[0].effect, "std.fs.write"));
    }
    MsLintFindingList lint = {0};
    ms_lint_modules(&arena, &checked.program, &checked.graph.lint, &lint);
    bool checked_fix = false;
    for (size_t i = 0; i < lint.len; i++) {
      if (!ms_span_is_text(ms_span_of_text(lint.ptr[i].code), "MSL116")) continue;
      checked_fix = true;
      CHECK(span_contains_text(lint.ptr[i].message, "in the file header"));
      CHECK(lint.ptr[i].has_fix);
      CHECK(lint.ptr[i].fix_pos.line == 2);
      CHECK(ms_span_is_text(lint.ptr[i].replacement, "// ms: allow_effect std.fs.write\n"));
    }
    CHECK(checked_fix);
    ms_lint_finding_list_free(&lint);
  }
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_effective_permits_intersection(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_permits.ms"), &entry_path);
  const char *src = "// ms: allow_effect std.fs.read\n"
                    "// ms: allow_effect std.net.*\n\n"
                    "// ms: allow_effect std.fs.*\n"
                    "fn clamped() Void {\n\treturn\n}\n\n"
                    "// ms: allow_effect std.net.dns\n"
                    "fn narrowed() Void {\n\treturn\n}\n\n"
                    "// ms: allow_effect std.console.write\n"
                    "fn disjoint() Void {\n\treturn\n}\n\n"
                    "fn main() Int {\n\treturn 0\n}\n";
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts));
  CHECK(checked.findings.len == 0);
  if (checked.checked) {
    const MsReach reach = ms_check_effects(&checked.program, &arena);
    const MsModuleInfo *mod = &checked.program.modules.ptr[0];
    for (uint32_t d = 0; d < mod->tree->ndecls; d++) {
      const MsDecl *decl = mod->tree->decls[d];
      if (decl->kind != MS_D_FN) continue;
      const MsSpan name = ms_names_span(checked.program.names, decl->u.fn.name);
      const uint32_t node = ms_reach_find(&reach, 0, decl->id);
      CHECK(node != UINT32_MAX);
      if (node == UINT32_MAX) continue;
      if (ms_span_is_text(name, "clamped")) {
        CHECK(reach.permits[node].count == 1);
        CHECK(effect_names_has(&reach.permits[node], ms_span_of_text("std.fs.read")));
      } else if (ms_span_is_text(name, "narrowed")) {
        CHECK(reach.permits[node].count == 1);
        CHECK(effect_names_has(&reach.permits[node], ms_span_of_text("std.net.dns")));
      } else if (ms_span_is_text(name, "disjoint")) {
        CHECK(reach.permits[node].count == 0);
      }
    }
  }
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_overlay_noncanonical_path(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_strbuild_append(&entry_path, ms_string_span(&tmp));
  ms_strbuild_append_text(&entry_path, "/./stdlib_effects_unit_noncanon.ms");
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path),
                               .text = ms_span_of_text("fn main() Int {\n\treturn 0\n}\n")};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts));
  CHECK(checked.findings.len == 0);
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_implicit_cleanup_wrappers_and_drop(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_cleanup.ms"), &entry_path);
  const char *src =
      "import DescriptorSource from \"@std/io/io.ms\"\n\n"
      "type FdBox {\n\tsrc DescriptorSource\n}\n\n"
      "enum FdHolder {\n\tHeld(src DescriptorSource)\n\tEmpty\n}\n\n"
      "type CustomDrop {\n\tid Int\n}\n\n"
      "// ms: effect custom.cleanup\n"
      "fn move CustomDrop.drop() Void {\n\tvoid self.id\n}\n\n"
      "fn peek(s &DescriptorSource) Int {\n\treturn s.id\n}\n\n"
      "fn via_struct() Void {\n\tb := FdBox(DescriptorSource(0))\n\tvoid b.src.id\n}\n\n"
      "fn via_enum() Void {\n\th := FdHolder.Held(DescriptorSource(0))\n\tvoid h\n}\n\n"
      "fn via_list() Void {\n\txs := [DescriptorSource(0)]\n\tvoid xs.length()\n}\n\n"
      "fn via_temp() Void {\n\tvoid DescriptorSource(0).id\n}\n\n"
      "fn via_move_param(s DescriptorSource) Void {\n\tvoid s.id\n}\n\n"
      "fn via_drop() Void {\n\td := CustomDrop(1)\n\tvoid d.id\n}\n\n"
      "fn main() Int {\n\treturn 0\n}\n";
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  const bool loaded = ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts);
  if (!loaded || checked.findings.len > 0) (void)ms_checked_input_report(&checked);
  CHECK(loaded);
  CHECK(checked.findings.len == 0);
  if (checked.checked) {
    const MsReach reach = ms_check_effects(&checked.program, &arena);
    const MsModuleInfo *mod = &checked.program.modules.ptr[0];
    size_t checked_fns = 0;
    for (uint32_t d = 0; d < mod->tree->ndecls; d++) {
      const MsDecl *decl = mod->tree->decls[d];
      if (decl->kind != MS_D_FN) continue;
      const MsSpan name = ms_names_span(checked.program.names, decl->u.fn.name);
      const uint32_t node = ms_reach_find(&reach, 0, decl->id);
      CHECK(node != UINT32_MAX);
      if (node == UINT32_MAX) continue;
      if (ms_span_is_text(name, "peek")) {
        CHECK(reach.declared[node].count == 0);
        checked_fns++;
      } else if (ms_span_is_text(name, "via_drop")) {
        CHECK(effect_names_has(&reach.declared[node], ms_span_of_text("custom.cleanup")));
        checked_fns++;
      } else if (!ms_span_is_text(name, "main")) {
        CHECK(effect_names_has(&reach.declared[node], ms_span_of_text("ffi")));
        checked_fns++;
      }
    }
    CHECK(checked_fns == 7);
  }
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_file_header_allow_fix_spacing(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_header_space.ms"), &entry_path);
  const char *src = "// ms:allow_effect std.fs.read\n\n"
                    "import (\n\tread_file, write_file from \"@std/os/fs.ms\",\n)\n\n"
                    "fn update(path &String) Void! {\n"
                    "\told := read_file(path).wait()?\n"
                    "\treturn write_file(path, old).wait()\n"
                    "}\n\n"
                    "fn main() Int {\n\treturn 0\n}\n";
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts));
  CHECK(checked.findings.len == 0);
  if (checked.checked) {
    MsLintFindingList lint = {0};
    ms_lint_modules(&arena, &checked.program, &checked.graph.lint, &lint);
    bool checked_fix = false;
    for (size_t i = 0; i < lint.len; i++) {
      if (!ms_span_is_text(ms_span_of_text(lint.ptr[i].code), "MSL116")) continue;
      checked_fix = true;
      CHECK(lint.ptr[i].has_fix);
      CHECK(lint.ptr[i].fix_pos.line == 2);
      CHECK(ms_span_is_text(lint.ptr[i].replacement, "// ms: allow_effect std.fs.write\n"));
    }
    CHECK(checked_fix);
    ms_lint_finding_list_free(&lint);
  }
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static bool has_violation_for(const MsReach *reach, const char *fn_name, const char *effect) {
  for (uint32_t i = 0; i < reach->violation_count; i++) {
    const MsReachViolation *v = &reach->violations[i];
    if (v->path_count > 0 && ms_span_is_text(v->path[0], fn_name) && ms_span_is_text(v->effect, effect)) return true;
  }
  return false;
}

static void test_implicit_hooks_and_match_cleanup(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_hooks.ms"), &entry_path);
  const char *src =
      "type Spy { n Int }\n"
      "// ms: effect audit.drop\n"
      "fn move Spy.drop() Void { return }\n"
      "enum SpyEnum {\n\tNone\n\tSome(s Spy)\n}\n"
      "fn via_match_temp() Int {\n\treturn match SpyEnum.Some(Spy(1)) {\n\t\tSpyEnum.Some(s) => s.n\n\t\tSpyEnum.None => 0\n\t}\n}\n"
      "type Iter { done Bool = false }\n"
      "// ms: effect audit.next\n"
      "fn var Iter.next() Int? {\n\tif self.done { return null }\n\tself.done = true\n\treturn 1\n}\n"
      "// ms: effect audit.iter_drop\n"
      "fn move Iter.drop() Void { return }\n"
      "type Bag { x Int }\n"
      "// ms: effect audit.iter\n"
      "fn Bag.iterate() Iter { return Iter() }\n"
      "fn loop_bag(b &Bag) Int {\n\tvar sum = 0\n\tfor v in b { sum += v }\n\treturn sum\n}\n"
      "type SpyGen { done Bool = false }\n"
      "fn var SpyGen.next() Spy? {\n\tif self.done { return null }\n\tself.done = true\n\treturn Spy(1)\n}\n"
      "fn loop_spy_gen() Int {\n\tvar sum = 0\n\tfor s in SpyGen() { sum += s.n }\n\treturn sum\n}\n"
      "type Key { id Int }\n"
      "// ms: effect audit.hash\n"
      "fn Key.hash() Int { return self.id }\n"
      "// ms: effect audit.eq\n"
      "fn Key.equals(other &Key) Bool { return self.id == other.id }\n"
      "fn map_lit() UInt {\n\tm := { Key(1): 2 }\n\treturn m.length()\n}\n"
      "fn map_idx(m &Map[Key, Int]) Int? { return m[Key(1)] }\n"
      "fn main() Int { return 0 }\n";
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts));
  CHECK(checked.findings.len == 0);
  if (checked.checked) {
    const MsReach reach = ms_check_effects(&checked.program, &arena);
    CHECK(has_violation_for(&reach, "via_match_temp", "audit.drop"));
    CHECK(has_violation_for(&reach, "loop_bag", "audit.iter"));
    CHECK(has_violation_for(&reach, "loop_bag", "audit.next"));
    CHECK(has_violation_for(&reach, "loop_bag", "audit.iter_drop"));
    CHECK(has_violation_for(&reach, "loop_spy_gen", "audit.drop"));
    CHECK(has_violation_for(&reach, "map_lit", "audit.hash"));
    CHECK(has_violation_for(&reach, "map_lit", "audit.eq"));
    CHECK(has_violation_for(&reach, "map_idx", "audit.hash"));
    CHECK(has_violation_for(&reach, "map_idx", "audit.eq"));
  }
  ms_checked_input_free(&checked);
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_arena_free(&arena);
}

static void test_recursive_declared_effect(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild entry_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_recursive.ms"), &entry_path);
  const char *src = "// ms: effect db.write\n"
                    "fn write_n(n Int) Void {\n\tif n > 0 { write_n(n - 1) }\n}\n"
                    "// ms: effect db.write\n"
                    "fn write_and_log(n Int) Void {\n\tif n > 0 { write_and_log(n - 1) }\n\tprint(\"x\")\n}\n"
                    "fn main() Int {\n\twrite_n(1)\n\twrite_and_log(1)\n\treturn 0\n}\n";
  const MsOverlayFile entry = {.path = ms_strbuild_span(&entry_path), .text = ms_span_of_text(src)};
  const MsOverlay overlay = {.files = &entry, .count = 1};
  const MsLoadOptions opts = {.overlay = &overlay};
  MsCheckedInput checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &checked, entry.path, MS_INPUT_ANALYSIS, &opts));
  CHECK(checked.findings.len == 0);
  if (checked.checked) {
    const MsReach reach = ms_check_effects(&checked.program, &arena);
    CHECK(!has_violation_for(&reach, "write_n", "db.write"));
    CHECK(!has_violation_for(&reach, "write_and_log", "db.write"));
    CHECK(has_violation_for(&reach, "write_and_log", "std.console.write"));
    CHECK(reach.violation_count == 1);
  }
  ms_strbuild_free(&entry_path);
  ms_string_release(&tmp);
  ms_checked_input_free(&checked);
  ms_arena_free(&arena);
}

static void test_directive_and_pattern_validation(void) {
  CHECK(ms_effect_valid_name(ms_span_of_text("db.write")));
  CHECK(ms_effect_valid_name(ms_span_of_text("ffi")));
  CHECK(!ms_effect_valid_name(ms_span_of_text("db.*")));
  CHECK(!ms_effect_valid_name(ms_span_of_text("a b")));
  CHECK(!ms_effect_valid_name(ms_span_of_text("std..read")));
  CHECK(!ms_effect_valid_name(ms_span_of_text(".read")));
  CHECK(ms_effect_valid_pattern(ms_span_of_text("*")));
  CHECK(ms_effect_valid_pattern(ms_span_of_text("std.net.*")));
  CHECK(ms_effect_valid_pattern(ms_span_of_text("*.read")));
  CHECK(!ms_effect_valid_pattern(ms_span_of_text("std.*.read")));
  CHECK(!ms_effect_valid_pattern(ms_span_of_text("*.fs.read")));
  CHECK(!ms_effect_valid_pattern(ms_span_of_text("std.fs.read std.fs.write")));
  CHECK(ms_effect_std_pattern_known(ms_span_of_text("std.net.dns")));
  CHECK(ms_effect_std_pattern_known(ms_span_of_text("std.net.*")));
  CHECK(ms_effect_std_pattern_known(ms_span_of_text("std.*")));
  CHECK(ms_effect_std_pattern_known(ms_span_of_text("db.write")));
  CHECK(!ms_effect_std_pattern_known(ms_span_of_text("std.fs.reed")));
  CHECK(!ms_effect_std_pattern_known(ms_span_of_text("std.network.*")));

  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild bad_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_bad_dirs.ms"), &bad_path);
  const char *bad_src = "// ms: allow_effect std.fs.reed\n"
                        "// ms: allow_effect std.*.read\n"
                        "// ms: allow_effect std.fs.read std.fs.write\n"
                        "// ms: effect db.write\n\n"
                        "// ms: effect db.*\n"
                        "fn f() Void {\n\treturn\n}\n"
                        "fn main() Int {\n\treturn 0\n}\n";
  const MsOverlayFile bad_entry = {.path = ms_strbuild_span(&bad_path), .text = ms_span_of_text(bad_src)};
  const MsOverlay bad_overlay = {.files = &bad_entry, .count = 1};
  const MsLoadOptions bad_opts = {.overlay = &bad_overlay};
  MsCheckedInput bad_checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &bad_checked, bad_entry.path, MS_INPUT_ANALYSIS, &bad_opts));
  CHECK(bad_checked.findings.len == 0);
  if (bad_checked.checked) {
    const MsReach reach = ms_check_effects(&bad_checked.program, &arena);
    CHECK(reach.directive_issue_count == 5);
  }
  ms_checked_input_free(&bad_checked);

  MsStrBuild tab_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_tab_dir.ms"), &tab_path);
  const char *tab_src = "// ms: allow_effect\tstd.console.write\n"
                        "fn hi() Void {\n\tprint(\"hi\")\n}\n"
                        "fn main() Int {\n\thi()\n\treturn 0\n}\n";
  const MsOverlayFile tab_entry = {.path = ms_strbuild_span(&tab_path), .text = ms_span_of_text(tab_src)};
  const MsOverlay tab_overlay = {.files = &tab_entry, .count = 1};
  const MsLoadOptions tab_opts = {.overlay = &tab_overlay};
  MsCheckedInput tab_checked = {0};
  CHECK(ms_checked_input_load_with(&arena, &tab_checked, tab_entry.path, MS_INPUT_ANALYSIS, &tab_opts));
  CHECK(tab_checked.findings.len == 0);
  if (tab_checked.checked) {
    const MsReach reach = ms_check_effects(&tab_checked.program, &arena);
    CHECK(reach.directive_issue_count == 0);
    CHECK(reach.violation_count == 0);
  }
  ms_checked_input_free(&tab_checked);
  ms_strbuild_free(&bad_path);
  ms_strbuild_free(&tab_path);
  ms_string_release(&tmp);
  ms_arena_free(&arena);
}

static void test_manifest_effect_validation(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();
  MsStrBuild man_path = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_ms.toml"), &man_path);
  const MsSpan path = ms_strbuild_span(&man_path);

  const char *cases[] = {
      "[project]\nname = \"a\"\nsource = \".\"\neffects = [\"std.*.read\"]\n",
      "[project]\nname = \"a\"\nsource = \".\"\neffects = [\"std.fs.reed\"]\n",
  };
  for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    CHECK(ms_file_write(path, ms_span_of_text(cases[i])));
    MsManifest manifest = {0};
    MsProjectError err = {0};
    CHECK(!ms_manifest_read(&arena, path, &manifest, &err));
    ms_manifest_free(&manifest);
  }

  const char *good = "[project]\nname = \"a\"\nsource = \".\"\neffects = [\"std.net.*\", \"std.net.dns\", \"*.read\", \"db.write\"]\n";
  CHECK(ms_file_write(path, ms_span_of_text(good)));
  MsManifest ok_manifest = {0};
  MsProjectError ok_err = {0};
  CHECK(ms_manifest_read(&arena, path, &ok_manifest, &ok_err));
  CHECK(ok_manifest.neffects == 4);
  ms_manifest_free(&ok_manifest);
  ms_path_remove(path);
  ms_strbuild_free(&man_path);
  ms_string_release(&tmp);
  ms_arena_free(&arena);
}

static void test_iface_default_unit_enum_and_nested_eq(void) {
  MsArena arena = ms_arena_new();
  MsString tmp = ms_temp_dir();

  /* 1. Interface default method body effects propagate to callers. */
  MsStrBuild p1 = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_iface_default.ms"), &p1);
  const char *s1 = "interface Speaker {\n"
                   "\tfn tag() Int\n"
                   "\tfn speak() Int {\n\t\tprint(\"side effect\")\n\t\treturn self.tag()\n\t}\n"
                   "}\n"
                   "type S {\n\tx Int\n}\n"
                   "fn S.tag() Int => return self.x\n"
                   "// ms: allow_effect none\n"
                   "fn pure_caller(s &S) Int {\n\treturn s.speak()\n}\n"
                   "fn main() Int {\n\treturn pure_caller(S(x: 1))\n}\n";
  const MsOverlayFile e1 = {.path = ms_strbuild_span(&p1), .text = ms_span_of_text(s1)};
  const MsOverlay o1 = {.files = &e1, .count = 1};
  MsCheckedInput c1 = {0};
  CHECK(ms_checked_input_load_with(&arena, &c1, e1.path, MS_INPUT_ANALYSIS, &(MsLoadOptions){.overlay = &o1}));
  CHECK(c1.findings.len == 0 && c1.checked);
  if (c1.checked) {
    const MsReach r = ms_check_effects(&c1.program, &arena);
    CHECK(r.violation_count == 2); /* Speaker.speak and pure_caller */
  }
  ms_checked_input_free(&c1);
  ms_strbuild_free(&p1);

  /* 2. Constructing a unit enum variant must not falsely inherit sibling variant cleanup effects. */
  MsStrBuild p2 = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_unit_enum.ms"), &p2);
  const char *s2 = "type Res {\n\tid Int\n}\n"
                   "// ms: allow_effect std.console.write\n"
                   "fn Res.close() Void {\n\tprint(\"closing\")\n}\n"
                   "enum Event {\n\tEmpty\n\tHeld(r Res)\n}\n"
                   "// ms: allow_effect none\n"
                   "fn make_empty() Event {\n\treturn Event.Empty\n}\n"
                   "fn main() Int {\n\t_ := make_empty()\n\treturn 0\n}\n";
  const MsOverlayFile e2 = {.path = ms_strbuild_span(&p2), .text = ms_span_of_text(s2)};
  const MsOverlay o2 = {.files = &e2, .count = 1};
  MsCheckedInput c2 = {0};
  CHECK(ms_checked_input_load_with(&arena, &c2, e2.path, MS_INPUT_ANALYSIS, &(MsLoadOptions){.overlay = &o2}));
  CHECK(c2.findings.len == 0 && c2.checked);
  if (c2.checked) {
    const MsReach r = ms_check_effects(&c2.program, &arena);
    CHECK(r.violation_count == 0);
  }
  ms_checked_input_free(&c2);
  ms_strbuild_free(&p2);

  /* 3. Structural == on a composite wrapper must propagate nested field equals() effects. */
  MsStrBuild p3 = ms_strbuild_new();
  ms_path_join(ms_string_span(&tmp), ms_span_of_text("stdlib_effects_unit_nested_eq.ms"), &p3);
  const char *s3 = "type Key {\n\tv Int\n}\n"
                   "// ms: allow_effect std.console.write\n"
                   "fn Key.equals(other &Key) Bool {\n\tprint(\"cmp\")\n\treturn self.v == other.v\n}\n"
                   "type Wrap {\n\tk Key\n}\n"
                   "// ms: allow_effect none\n"
                   "fn same(a &Wrap, b &Wrap) Bool {\n\treturn a == b\n}\n"
                   "fn main() Int {\n\t_ := same(Wrap(k: Key(v: 1)), Wrap(k: Key(v: 1)))\n\treturn 0\n}\n";
  const MsOverlayFile e3 = {.path = ms_strbuild_span(&p3), .text = ms_span_of_text(s3)};
  const MsOverlay o3 = {.files = &e3, .count = 1};
  MsCheckedInput c3 = {0};
  CHECK(ms_checked_input_load_with(&arena, &c3, e3.path, MS_INPUT_ANALYSIS, &(MsLoadOptions){.overlay = &o3}));
  CHECK(c3.findings.len == 0 && c3.checked);
  if (c3.checked) {
    const MsReach r = ms_check_effects(&c3.program, &arena);
    CHECK(r.violation_count == 1);
    if (r.violation_count == 1) CHECK(ms_span_is_text(r.violations[0].effect, "std.console.write"));
  }
  ms_checked_input_free(&c3);
  ms_strbuild_free(&p3);

  ms_string_release(&tmp);
  ms_arena_free(&arena);
}

int main(void) {
  test_stdlib_effects();
  test_descriptor_implicit_close_requires_ffi();
  test_implicit_cleanup_wrappers_and_drop();
  test_implicit_hooks_and_match_cleanup();
  test_recursive_declared_effect();
  test_directive_and_pattern_validation();
  test_manifest_effect_validation();
  test_file_header_allow_fix();
  test_file_header_allow_fix_spacing();
  test_effective_permits_intersection();
  test_guide_surfaces_method_effects();
  test_overlay_noncanonical_path();
  test_iface_default_unit_enum_and_nested_eq();
  return failures == 0 ? 0 : 1;
}
