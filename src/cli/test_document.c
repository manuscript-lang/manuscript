/* Owns test_document.h. */
#include "cli/test_document.h"

#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#include <pcre2.h>

#include "base/alloc.h"
#include "base/list.h"
#include "base/message.h"
#include "base/path.h"
#include "base/utf8.h"
#include "tooling/diag_json.h"

struct TestRegex {
  pcre2_code *code;
  pcre2_match_context *context;
  pcre2_match_data *match_data;
};

static TestRegex *cli_re_compile(MsSpan pat, MsStrBuild *error) {
  pcre2_compile_context *opt = pcre2_compile_context_create(NULL);
  if (opt == NULL) {
    ms_strbuild_append_text(error, "out of memory at column 1");
    return NULL;
  }
  pcre2_set_newline(opt, PCRE2_NEWLINE_LF);
  int ce = 0;
  PCRE2_SIZE off = 0;
  pcre2_code *code = pcre2_compile((PCRE2_SPTR)(pat.ptr != NULL ? (const void *)pat.ptr : ""), pat.len,
                                   PCRE2_UTF | PCRE2_UCP | PCRE2_DOLLAR_ENDONLY | PCRE2_NEVER_BACKSLASH_C, &ce, &off, opt);
  pcre2_compile_context_free(opt);
  if (code == NULL) {
    PCRE2_UCHAR txt[160];
    const char *m = pcre2_get_error_message(ce, txt, sizeof txt) >= 0 ? (const char *)txt : "invalid pattern";
    size_t col = 1;
    for (size_t i = 0; i < (size_t)off && i < pat.len; i++) {
      if (!ms_utf8_is_continuation(pat.ptr[i])) col++;
    }
    ms_strbuild_printf(error, "%s at column %zu", m, col);
    return NULL;
  }
  uint32_t backref = 0;
  pcre2_pattern_info(code, PCRE2_INFO_BACKREFMAX, &backref);
  pcre2_match_context *ctx = backref == 0 ? pcre2_match_context_create(NULL) : NULL;
  pcre2_match_data *md = ctx != NULL ? pcre2_match_data_create_from_pattern(code, NULL) : NULL;
  if (md == NULL) {
    ms_strbuild_append_text(error, backref != 0 ? "back-references and subroutine calls are not supported at column 1"
                                               : "out of memory at column 1");
    if (ctx != NULL) pcre2_match_context_free(ctx);
    pcre2_code_free(code);
    return NULL;
  }
  pcre2_set_match_limit(ctx, 10000000u);
  pcre2_set_depth_limit(ctx, 250000u);
  pcre2_set_heap_limit(ctx, 32768u);
  TestRegex *re = ms_alloc(sizeof *re);
  *re = (TestRegex){.code = code, .context = ctx, .match_data = md};
  return re;
}

static TestRegex *compile_filter(MsArena *arena, const char *flag, MsSpan pattern, MsSpan *error) {
  if (pattern.len == 0) {
    return NULL;
  }
  MsStrBuild reason = ms_strbuild_new();
  TestRegex *re = cli_re_compile(pattern, &reason);
  if (re == NULL) {
    /* `<reason> at column N`: the Rust CLI shows the pattern with a caret under the column. */
    MsSpan text = ms_strbuild_span(&reason);
    size_t column = 1;
    size_t at = 0;
    if (ms_span_find(text, ms_span_of_text(" at column "), &at)) {
      for (size_t i = at + 11; i < text.len && text.ptr[i] >= '0' && text.ptr[i] <= '9'; i++) {
        column = (i == at + 11 ? 0 : column * 10) + (size_t)(text.ptr[i] - '0');
      }
      text = ms_span_of(text.ptr, at);
    }
    MsStrBuild message = ms_strbuild_new();
    ms_strbuild_append(&message, ms_message_format(arena, "invalid %s: regex parse error:\n    %S\n    ", flag, pattern));
    for (size_t i = 1; i < column; i++) {
      ms_strbuild_append_text(&message, " ");
    }
    ms_strbuild_append(&message, ms_message_format(arena, "^\nerror: %S; supply a valid regular expression", text));
    *error = ms_arena_copy(arena, ms_strbuild_span(&message));
    ms_strbuild_free(&message);
  }
  ms_strbuild_free(&reason);
  return re;
}

static bool test_filters_compile(MsArena *arena, const MsTestOptions *options, TestFilters *out, MsSpan *error) {
  *out = (TestFilters){0};
  out->matching = compile_filter(arena, "--match", options->matching, error);
  if (options->matching.len > 0 && out->matching == NULL) {
    return false;
  }
  out->exclude = compile_filter(arena, "--exclude", options->exclude, error);
  if (options->exclude.len > 0 && out->exclude == NULL) {
    test_filters_free(out);
    return false;
  }
  return true;
}

static void cli_re_free(TestRegex *re) {
  if (re == NULL) return;
  pcre2_match_data_free(re->match_data);
  pcre2_match_context_free(re->context);
  pcre2_code_free(re->code);
  ms_free(re);
}

void test_filters_free(TestFilters *filters) {
  cli_re_free(filters->matching);
  cli_re_free(filters->exclude);
  *filters = (TestFilters){0};
}

static bool found_in(const TestRegex *re, MsSpan name) {
  return re != NULL &&
         pcre2_match(re->code, (PCRE2_SPTR)(name.ptr != NULL ? (const void *)name.ptr : ""), name.len, 0, 0,
                     re->match_data, re->context) >= 0;
}

bool test_plan_select(MsArena *arena, const MsSpanList *names, const MsTestOptions *options, const char *noun,
                      TestPlan *plan, MsSpan *error) {
  TestFilters filters = {0};
  if (!test_filters_compile(arena, options, &filters, error)) {
    return false;
  }
  plan->selected = MS_ARENA_NEW_ARRAY(arena, size_t, names->len + 1);
  plan->count = 0;
  bool *found = MS_ARENA_NEW_ARRAY(arena, bool, options->names.len + 1);
  for (size_t i = 0; i < names->len; i++) {
    bool exact = options->names.len == 0;
    for (size_t n = 0; n < options->names.len; n++) {
      if (ms_span_equal(options->names.ptr[n], names->ptr[i])) {
        exact = true;
        found[n] = true;
      }
    }
    size_t at = 0;
    const bool kept = (filters.matching == NULL || found_in(filters.matching, names->ptr[i])) &&
                      (filters.exclude == NULL || !found_in(filters.exclude, names->ptr[i]));
    if (exact && kept && (options->filter.len == 0 || ms_span_find(names->ptr[i], options->filter, &at))) {
      plan->selected[plan->count++] = i;
    }
  }
  test_filters_free(&filters);
  for (size_t n = 0; n < options->names.len; n++) {
    if (!found[n]) {
      *error = ms_message_format(arena, "unknown %s \"%S\"; use --list to find full module::name identities", noun,
                                 options->names.ptr[n]);
      return false;
    }
  }
  return true;
}

void test_plan_shuffle(TestPlan *plan, int64_t seed) {
  uint64_t state = (uint64_t)seed ^ 0x9E3779B97F4A7C15ULL;
  for (size_t i = plan->count; i-- > 1;) {
    state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    const size_t at = (size_t)(z % (i + 1));
    const size_t held = plan->selected[i];
    plan->selected[i] = plan->selected[at];
    plan->selected[at] = held;
  }
}

/* The position `file:line:column` that ends a failure's text (`\n  at f.ms:30:5`), or false. */
static bool test_failure_position(MsSpan message, MsSpan *file, int64_t *line, int64_t *column) {
  size_t at = message.len;
  int64_t numbers[2] = {0, 0};
  for (int part = 1; part >= 0; part--) {
    size_t end = at;
    while (at > 0 && message.ptr[at - 1] >= '0' && message.ptr[at - 1] <= '9') {
      at--;
    }
    if (at == end || at == 0 || message.ptr[at - 1] != ':') {
      return false;
    }
    for (size_t i = at; i < end; i++) {
      numbers[part] = numbers[part] * 10 + (message.ptr[i] - '0');
    }
    at--;
  }
  const size_t file_end = at;
  size_t start = file_end;
  while (start > 0 && message.ptr[start - 1] != ' ') {
    start--;
  }
  if (start < 6 || start == file_end || !ms_span_starts_with_text(ms_span_of(message.ptr + start - 6, 6), "\n  at ")) {
    return false;
  }
  *file = ms_span_of(message.ptr + start, file_end - start);
  *line = numbers[0];
  *column = numbers[1];
  return true;
}

static void write_case(MsStrBuild *out, size_t index, const DocumentCase *row) {
  ms_strbuild_printf(out, "%s    {\n      \"index\": %zu,\n      \"duration_ns\": %lld,\n      \"name\": ", index == 0 ? "" : ",\n",
                     index, (long long)row->nanos);
  ms_json_string(out, row->name);
  ms_strbuild_printf(out, ",\n      \"status\": \"%s\"", row->status);
  if (row->failure.len > 0) {
    ms_strbuild_append_text(out, ",\n      \"failure\": ");
    ms_json_string(out, row->failure);
    MsSpan file;
    int64_t line, column;
    if (test_failure_position(row->failure, &file, &line, &column)) {
      ms_strbuild_append_text(out, ",\n      \"position\": {\n        \"file\": ");
      ms_json_string(out, file);
      ms_strbuild_printf(out, ",\n        \"line\": %lld,\n        \"column\": %lld,\n        \"offset\": 0\n      }",
                         (long long)line, (long long)column);
    }
  }
  if (row->fault.len > 0) {
    ms_strbuild_append_text(out, ",\n      \"fault\": ");
    ms_strbuild_append(out, row->fault);
  }
  if (row->stats != NULL) {
    ms_strbuild_append_text(out, ",\n      \"stats\": ");
    ms_json_write(out, row->stats, 3);
  }
  ms_strbuild_append_text(out, "\n    }");
}

void test_document_diagnostic(MsStrBuild *out, const char *phase, MsSpan message, MsSpan file, uint32_t line) {
  ms_strbuild_append_text(out, "    {\n      \"code\": \"MST001\",\n      \"phase\": ");
  ms_json_string(out, ms_span_of_text(phase));
  ms_strbuild_append_text(out, ",\n      \"message\": ");
  ms_json_string(out, message);
  ms_strbuild_append_text(out, ",\n      \"position\": ");
  ms_json_position(out, file, (MsPos){.line = line, .column = line > 0 ? 1U : 0U}, 3);
  ms_strbuild_append_text(out, "\n    }");
}

static size_t count_status(const TestDocument *document, const char *status) {
  size_t count = 0;
  for (size_t i = 0; i < document->count; i++) {
    count += ms_span_is_text(ms_span_of_text(document->cases[i].status), status);
  }
  return count;
}

static const char BASE64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void write_base64(MsStrBuild *out, MsSpan bytes) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < bytes.len; i += 3) {
    const size_t left = bytes.len - i;
    const uint32_t word = (uint32_t)bytes.ptr[i] << 16 | (left > 1 ? (uint32_t)bytes.ptr[i + 1] << 8 : 0) |
                          (left > 2 ? (uint32_t)bytes.ptr[i + 2] : 0);
    ms_strbuild_append_byte(out, (uint8_t)BASE64[(word >> 18) & 63]);
    ms_strbuild_append_byte(out, (uint8_t)BASE64[(word >> 12) & 63]);
    ms_strbuild_append_byte(out, left > 1 ? (uint8_t)BASE64[(word >> 6) & 63] : '=');
    ms_strbuild_append_byte(out, left > 2 ? (uint8_t)BASE64[word & 63] : '=');
  }
  ms_strbuild_append_byte(out, '"');
}

/* Appends the document and its closing newline. */
static void test_document_write(const TestDocument *document, MsStrBuild *out) {
  ms_strbuild_append_text(out, "{\n");
  if (document->listed) {
    ms_strbuild_append_text(out, "  \"listed\": true,\n");
  }
  if (document->repeat > 0) {
    ms_strbuild_printf(out, "  \"repeat\": %zu,\n", document->repeat);
  }
  if (document->has_shuffle) {
    ms_strbuild_printf(out, "  \"shuffle_seed\": %lld,\n", (long long)document->shuffle_seed);
  }
  ms_strbuild_printf(out, "  \"format\": 1,\n  \"source_root\": ");
  ms_json_string(out, document->source_root);
  ms_strbuild_printf(out, ",\n  \"%s\": [", document->bench ? "benches" : "tests");
  if (document->count > 0) {
    ms_strbuild_append_byte(out, '\n');
  }
  for (size_t i = 0; i < document->count; i++) {
    write_case(out, i, &document->cases[i]);
  }
  ms_strbuild_append_text(out, document->count > 0 ? "\n  ]" : "]");
  const size_t passed = count_status(document, "passed");
  const size_t failed = count_status(document, "failed");
  const size_t skipped = count_status(document, "skipped");
  const size_t not_run = document->completed ? document->count - (passed + failed + skipped) : 0;
  ms_strbuild_printf(out,
                     ",\n  \"summary\": {\n    \"available\": %zu,\n    \"selected\": %zu,\n    \"passed\": %zu,\n    "
                     "\"failed\": %zu,\n    \"skipped\": %zu,\n    \"not_run\": %zu,\n    \"duration_ns\": %lld\n  },\n  "
                     "\"completed\": %s,\n  \"exit_code\": %d",
                     document->available, document->count, passed, failed, skipped, not_run, (long long)document->nanos,
                     document->completed ? "true" : "false", document->exit_code);
  if (document->reason.len > 0) {
    ms_strbuild_append_text(out, ",\n  \"reason\": ");
    ms_json_string(out, document->reason);
  }
  const bool text = ms_utf8_is_valid(document->output.ptr, document->output.len);
  ms_strbuild_append_text(out, ",\n  \"stdout\": ");
  ms_json_string(out, text ? document->output : ms_span_of_text(""));
  if (!text) {
    ms_strbuild_append_text(out, ",\n  \"stdout_base64\": ");
    write_base64(out, document->output);
  }
  ms_strbuild_append_text(out, ",\n  \"diagnostics\": [");
  if (document->diagnostics.len > 0) {
    ms_strbuild_append_byte(out, '\n');
    ms_strbuild_append(out, document->diagnostics);
    ms_strbuild_append_text(out, "\n  ]\n}\n");
  } else {
    ms_strbuild_append_text(out, "]\n}\n");
  }
}

MS_LIST_DEFINE(DocCaseList, doc_case_list, DocumentCase)

typedef struct TestDocumentBatch {
  bool active, has_doc, bench, listed, completed, has_shuffle;
  size_t repeat, available;
  int64_t shuffle_seed, nanos;
  int exit_code;
  MsSpan source_root, reason;
  DocCaseList cases;
  MsStrBuild output, diagnostics;
} TestDocumentBatch;

static MsStrBuild *capture;
static MsStrBuild *doc_capture;
static MsStrBuild *err_capture;
static TestDocumentBatch batch_state;

static MsSpan common_root(MsSpan a, MsSpan b) {
  if (a.len == 0) return b;
  if (b.len == 0) return a;
  while (a.len > 0) {
    if (ms_span_equal(a, b) ||
        (ms_span_starts_with(b, a) && b.len > a.len && (b.ptr[a.len] == '/' || b.ptr[a.len] == '\\'))) {
      return a;
    }
    const MsSpan parent = ms_path_parent(a);
    if (ms_span_equal(parent, a)) break;
    a = parent;
  }
  return a;
}

static void emit_document(const TestDocument *document) {
  MsStrBuild *printed = capture;
  capture = NULL;
  MsStrBuild out = ms_strbuild_new();
  test_document_write(document, &out);
  if (doc_capture != NULL) {
    ms_strbuild_append(doc_capture, ms_strbuild_span(&out));
  } else {
    test_print(stdout, ms_strbuild_span(&out));
  }
  ms_strbuild_free(&out);
  capture = printed;
}

void test_output_capture(MsStrBuild *into) {
  capture = into;
}

void test_document_capture(MsStrBuild *into) {
  doc_capture = into;
}

void test_error_capture(MsStrBuild *into) {
  err_capture = into;
}

bool test_capturing(void) {
  return capture != NULL;
}

bool test_selection_valid(MsArena *arena, const MsTestOptions *options) {
  TestFilters filters = {0};
  MsSpan error = {0};
  const bool valid = test_filters_compile(arena, options, &filters, &error);
  test_filters_free(&filters);
  if (!valid) {
    test_print(stderr, ms_message_format(arena, "%S\n", error));
  }
  return valid;
}

void test_print(FILE *stream, MsSpan text) {
  if (stream == stdout && capture != NULL) {
    ms_strbuild_append(capture, text);
    return;
  }
  if (stream == stderr && err_capture != NULL) {
    ms_strbuild_append(err_capture, text);
    return;
  }
  (void)fwrite(text.ptr, 1, text.len, stream);
}

void test_print_summary(const char *noun, size_t ran, size_t failed, size_t skipped, size_t not_run) {
  MsStrBuild line = ms_strbuild_new();
  ms_strbuild_printf(&line, "%zu %s, %zu failed", ran, noun, failed);
  if (skipped > 0) {
    ms_strbuild_printf(&line, ", %zu skipped", skipped);
  }
  if (not_run > 0) {
    ms_strbuild_printf(&line, ", %zu not run", not_run);
  }
  ms_strbuild_append_byte(&line, '\n');
  test_print(stdout, ms_strbuild_span(&line));
  ms_strbuild_free(&line);
}

void test_document_batch_begin(void) {
  batch_state = (TestDocumentBatch){.active = true, .completed = true, .listed = true,
                                    .output = ms_strbuild_new(), .diagnostics = ms_strbuild_new()};
}

void test_document_batch_end(void) {
  if (!batch_state.active) {
    return;
  }
  if (capture != NULL && ms_strbuild_span(capture).len > 0) {
    ms_strbuild_append(&batch_state.output, ms_strbuild_span(capture));
    ms_strbuild_clear(capture);
  }
  TestDocumentBatch done = batch_state;
  batch_state = (TestDocumentBatch){0};
  if (done.has_doc && capture != NULL) {
    const MsSpan reason = done.exit_code != 0 ? done.reason
                          : done.listed       ? ms_span_of_text("listed")
                          : done.cases.len == 0 ? ms_span_of_text("no_tests")
                                                : (MsSpan){0};
    TestDocument merged = {.bench = done.bench, .listed = done.listed, .completed = done.completed,
                           .has_shuffle = done.has_shuffle, .repeat = done.repeat, .shuffle_seed = done.shuffle_seed,
                           .source_root = done.source_root, .cases = done.cases.ptr, .count = done.cases.len,
                           .available = done.available, .exit_code = done.exit_code, .reason = reason,
                           .nanos = done.nanos, .output = ms_strbuild_span(&done.output),
                           .diagnostics = ms_strbuild_span(&done.diagnostics)};
    emit_document(&merged);
  }
  doc_case_list_free(&done.cases);
  ms_strbuild_free(&done.output);
  ms_strbuild_free(&done.diagnostics);
}

void test_document_finish(TestDocument *document) {
  if (capture == NULL) {
    return;
  }
  if (batch_state.active) {
    if (!batch_state.has_doc) {
      batch_state.has_doc = true;
      batch_state.bench = document->bench;
      batch_state.repeat = document->repeat;
      batch_state.has_shuffle = document->has_shuffle;
      batch_state.shuffle_seed = document->shuffle_seed;
      batch_state.source_root = document->source_root;
    } else {
      batch_state.source_root = common_root(batch_state.source_root, document->source_root);
    }
    batch_state.listed = batch_state.listed && document->listed;
    batch_state.completed = batch_state.completed && document->completed;
    batch_state.available += document->available;
    batch_state.nanos += document->nanos;
    if (document->exit_code > batch_state.exit_code) {
      batch_state.exit_code = document->exit_code;
    }
    if (document->exit_code != 0 && document->reason.len > 0 && batch_state.reason.len == 0) {
      batch_state.reason = document->reason;
    }
    for (size_t i = 0; i < document->count; i++) {
      doc_case_list_push(&batch_state.cases, document->cases[i]);
    }
    if (document->diagnostics.len > 0) {
      if (ms_strbuild_span(&batch_state.diagnostics).len > 0) {
        ms_strbuild_append_text(&batch_state.diagnostics, ",\n");
      }
      ms_strbuild_append(&batch_state.diagnostics, document->diagnostics);
    }
    if (ms_strbuild_span(capture).len > 0) {
      ms_strbuild_append(&batch_state.output, ms_strbuild_span(capture));
      ms_strbuild_clear(capture);
    }
    return;
  }
  document->output = ms_strbuild_span(capture);
  emit_document(document);
}

int test_fail_early(MsArena *arena, MsSpan source_root, MsSpan input, bool bench, const char *phase, MsSpan message) {
  test_print(stderr, ms_message_format(arena, "%S\n", message));
  if (capture != NULL) {
    MsStrBuild entry = ms_strbuild_new();
    test_document_diagnostic(&entry, phase, message, input, 1);
    TestDocument document = {.bench = bench, .source_root = source_root, .exit_code = 1,
                             .reason = ms_message_format(arena, "%s_error", phase),
                             .diagnostics = ms_arena_copy(arena, ms_strbuild_span(&entry))};
    ms_strbuild_free(&entry);
    test_document_finish(&document);
  }
  return 1;
}
