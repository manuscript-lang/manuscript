/* lsp/lsp_analysis.c: open documents and their diagnostics. Each document is checked as the entry of its own graph, with
 * every open document's unsaved text in place of disk, and only the findings that sit in that document are shown. */
#include "lsp/lsp_analysis.h"

#include <stdlib.h>
#include <string.h>

#include "base/alloc.h"
#include "base/arena.h"
#include "base/cstr.h"
#include "base/file.h"
#include "base/path.h"
#include "base/message.h"
#include "tooling/checked_input.h"
#include "compiler/check/program.h"
#include "tooling/findings.h"
#include "lsp/lsp_internal.h"
#include "lsp/lsp_workspace.h"
#include "compiler/project/manifest.h"
#include "tooling/diag_json.h"
#include "tooling/lint.h"

MsSpan lsp_path_uri(const LspDocList *docs, MsArena *arena, MsSpan path) {
  for (size_t i = 0; i < docs->len; i++) {
    if (ms_span_equal(ms_string_span(&docs->ptr[i].path), path)) return ms_arena_copy(arena, ms_string_span(&docs->ptr[i].uri));
  }
  MsStrBuild uri = ms_strbuild_new();
  lsp_file_uri(path, &uri);
  const MsSpan copy = ms_message_take_builder(arena, &uri);
  return copy;
}

/* The latest analyses, one per entry file, valid while no open document changed (`generation`). */
enum { CACHE_SLOTS = 8 };

typedef struct CacheSlot {
  LspAnalysis value;
  MsString path;
  uint64_t generation, used;
  bool valid;
} CacheSlot;

struct LspAnalysisState {
  uint64_t generation;
  MsStrBuild changed_files;
  bool everything_changed;
  CacheSlot cache[CACHE_SLOTS];
  uint64_t clock_tick;
  MsStdCache *std;
  void *bundled_imports;
  void (*bundled_imports_free)(void *);
};

void lsp_docs_init(LspDocList *docs) {
  *docs = (LspDocList){0};
  LspAnalysisState *state = ms_alloc_zeroed(sizeof *state);
  state->generation = 1;
  state->changed_files = ms_strbuild_new();
  docs->state = state;
}

void lsp_docs_free(LspDocList *docs) {
  for (size_t i = 0; i < docs->len; i++) {
    ms_string_release(&docs->ptr[i].uri);
    ms_string_release(&docs->ptr[i].path);
    ms_string_release(&docs->ptr[i].text);
    ms_string_release(&docs->ptr[i].published);
    ms_string_release(&docs->ptr[i].deps);
  }
  ms_free(docs->ptr);
  LspAnalysisState *state = docs->state;
  if (state != NULL) {
    for (size_t i = 0; i < CACHE_SLOTS; i++) {
      if (state->cache[i].valid) {
        lsp_analysis_release(&state->cache[i].value);
        ms_string_release(&state->cache[i].path);
      }
    }
    ms_strbuild_free(&state->changed_files);
    if (state->std != NULL) ms_std_cache_free(state->std);
    if (state->bundled_imports != NULL && state->bundled_imports_free != NULL) {
      state->bundled_imports_free(state->bundled_imports);
    }
    ms_free(state);
  }
  *docs = (LspDocList){0};
}

void *lsp_docs_bundled_imports(const LspDocList *docs) {
  return docs->state != NULL ? docs->state->bundled_imports : NULL;
}

bool lsp_docs_set_bundled_imports(const LspDocList *docs, void *data, void (*release)(void *)) {
  if (docs->state == NULL) return false;
  if (docs->state->bundled_imports != NULL && docs->state->bundled_imports_free != NULL) {
    docs->state->bundled_imports_free(docs->state->bundled_imports);
  }
  docs->state->bundled_imports = data;
  docs->state->bundled_imports_free = release;
  return true;
}

static void doc_push(LspDocList *docs, LspDoc doc) {
  if (docs->len == docs->cap) {
    const size_t next = docs->cap == 0 ? 8 : docs->cap * 2;
    docs->ptr = ms_realloc(docs->ptr, next * sizeof *docs->ptr);
    docs->cap = next;
  }
  docs->ptr[docs->len++] = doc;
}

static void note_changed(LspAnalysisState *state, MsSpan path) {
  if (state == NULL) return;
  ms_strbuild_append(&state->changed_files, path);
  ms_strbuild_append_byte(&state->changed_files, '\n');
}

/* Whether a line of `lines` equals `path`. */
static bool has_line(MsSpan lines, MsSpan path) {
  size_t start = 0;
  for (size_t i = 0; i <= lines.len; i++) {
    if (i < lines.len && lines.ptr[i] != '\n') continue;
    if (i - start == path.len && ms_span_equal((MsSpan){lines.ptr + start, i - start}, path)) return true;
    start = i + 1;
  }
  return false;
}

/* Whether the diagnostics of `doc` can have changed since they were published. */
static bool needs_analysis(const LspAnalysisState *state, const LspDoc *doc) {
  if (state == NULL || state->everything_changed || doc->dirty || ms_string_span(&doc->deps).len == 0) return true;
  const MsSpan deps = ms_string_span(&doc->deps);
  const MsSpan changed = ms_strbuild_span(&state->changed_files);
  size_t start = 0;
  for (size_t i = 0; i <= changed.len; i++) {
    if (i < changed.len && changed.ptr[i] != '\n') continue;
    if (i > start && has_line(deps, (MsSpan){changed.ptr + start, i - start})) return true;
    start = i + 1;
  }
  return false;
}

LspDoc *lsp_doc_find(const LspDocList *docs, MsSpan uri) {
  for (size_t i = 0; i < docs->len; i++) {
    if (ms_span_equal(ms_string_span(&docs->ptr[i].uri), uri)) return &docs->ptr[i];
  }
  return NULL;
}

/* `path` as the project loader spells it. A client names a file by the path it knows (`/var/...` on macOS, where the
 * temporary directory is a symlink to `/private/var`), the loader by its real path, and a document is found again
 * from the loader's paths by equality. A file that does not exist yet (the stand-in of a bundled module) keeps its
 * name under its real directory. */
void lsp_canonicalize_path(MsStrBuild *path) {
  const MsSpan text = ms_strbuild_span(path);
  MsString real = ms_string_empty();
  MsStrBuild result = ms_strbuild_new();
  if (ms_file_real_path(text, &real)) {
    ms_strbuild_append(&result, ms_string_span(&real));
  } else if (ms_file_real_path(ms_path_parent(text), &real)) {
    ms_path_append_joined(&result, ms_string_span(&real), ms_path_base(text));
  } else {
    ms_strbuild_free(&result);
    return;
  }
  ms_string_release(&real);
  ms_strbuild_free(path);
  *path = result;
}

void lsp_doc_set(LspDocList *docs, MsSpan uri, int64_t version, MsSpan text) {
  LspDoc *doc = lsp_doc_find(docs, uri);
  if (doc == NULL) {
    MsStrBuild path = ms_strbuild_new();
    if (lsp_uri_is_standard_library(uri)) {
      /* A bundled module is checked as a file of its own in the temporary directory, which exists on every host; its text
       * comes from the overlay. */
      MsString temp = ms_temp_dir();
      ms_strbuild_append(&path, ms_string_span(&temp));
      ms_string_release(&temp);
      ms_strbuild_append_text(&path, "/" LSP_BUNDLED_PREFIX);
      MsSpan name = {0};
      if (lsp_uri_standard_module(uri, &name)) {
        for (size_t i = 0; i < name.len; i++) ms_strbuild_append_byte(&path, name.ptr[i] == '/' ? '-' : name.ptr[i]);
      }
    } else {
      lsp_uri_filename(uri, &path);
    }
    lsp_canonicalize_path(&path);
    doc_push(docs, (LspDoc){.uri = ms_string_from_span(uri), .path = ms_strbuild_finish(&path)});
    doc = &docs->ptr[docs->len - 1];
  }
  const MsString text_copy = ms_string_from_span(text); /* `text` may alias the old text */
  ms_string_release(&doc->text);
  doc->text = text_copy;
  doc->version = version;
  doc->dirty = true;
  if (docs->state != NULL) {
    note_changed(docs->state, ms_string_span(&doc->path));
    docs->state->generation++;
  }
}

void lsp_doc_remove(LspDocList *docs, MsSpan uri) {
  for (size_t i = 0; i < docs->len; i++) {
    LspDoc *doc = &docs->ptr[i];
    if (!ms_span_equal(ms_string_span(&doc->uri), uri)) continue;
    MsString gone = doc->path;
    ms_string_release(&doc->uri);
    ms_string_release(&doc->text);
    ms_string_release(&doc->published);
    ms_string_release(&doc->deps);
    memmove(doc, doc + 1, (docs->len - i - 1) * sizeof *doc);
    docs->len--;
    if (docs->state != NULL) {
      note_changed(docs->state, ms_string_span(&gone));
      docs->state->generation++;
    }
    ms_string_release(&gone);
    return;
  }
}

MsSpan lsp_absolute_file(MsArena *arena, MsSpan source_root, MsSpan file) {
  if (ms_path_is_absolute(file) || source_root.len == 0) return file;
  MsStrBuild joined = ms_strbuild_new();
  ms_path_append_joined(&joined, source_root, file);
  const MsSpan result = ms_message_take_builder(arena, &joined);
  return result;
}

void lsp_analysis_invalidate(LspDocList *docs) {
  if (docs->state == NULL) return;
  docs->state->generation++;
  docs->state->everything_changed = true;
}

void lsp_analyze(const LspDocList *docs, const LspDoc *doc, LspAnalysis *out) {
  LspAnalysisState *state = docs->state;
  if (state == NULL) {
    lsp_analyze_changed(docs, doc, NULL, 0, out);
    return;
  }
  CacheSlot *victim = &state->cache[0];
  for (size_t i = 0; i < CACHE_SLOTS; i++) {
    CacheSlot *slot = &state->cache[i];
    if (slot->valid && slot->generation == state->generation && ms_string_equal(&slot->path, &doc->path)) {
      slot->used = ++state->clock_tick;
      *out = slot->value;
      out->cached = true;
      return;
    }
    if (!slot->valid || (victim->valid && slot->used < victim->used)) victim = slot;
  }
  if (victim->valid) {
    lsp_analysis_release(&victim->value);
    ms_string_release(&victim->path);
  }
  lsp_analyze_changed(docs, doc, NULL, 0, &victim->value);
  victim->path = ms_string_from_span(ms_string_span(&doc->path));
  victim->generation = state->generation;
  victim->used = ++state->clock_tick;
  victim->valid = true;
  *out = victim->value;
  out->cached = true;
}

void lsp_analyze_scan(const LspDocList *docs, const LspDoc *doc, LspAnalysis *out) {
  LspAnalysisState *state = docs->state;
  for (size_t i = 0; state != NULL && i < CACHE_SLOTS; i++) {
    CacheSlot *slot = &state->cache[i];
    if (slot->valid && slot->generation == state->generation && ms_string_equal(&slot->path, &doc->path)) {
      *out = slot->value;
      out->cached = true;
      return;
    }
  }
  lsp_analyze_changed(docs, doc, NULL, 0, out);
}

/* The bundled modules parsed once for the session: the editor checks after every keystroke, and parsing them was a fifth
 * of each check. The server analyzes on one thread, and the trees are never written once built. */
static const MsStdCache *lsp_std_cache(const LspDocList *docs) {
  LspAnalysisState *state = docs->state;
  if (state == NULL) return NULL;
  if (state->std == NULL) {
    state->std = ms_std_cache_new();
  }
  return state->std;
}

void lsp_analyze_changed(const LspDocList *docs, const LspDoc *doc, const MsOverlayFile *changed, size_t count,
                         LspAnalysis *out) {
  *out = (LspAnalysis){.arena = malloc(sizeof *out->arena)};
  *out->arena = ms_arena_new();
  out->checked.std_cache = lsp_std_cache(docs);
  MsOverlayFile *files = malloc((docs->len + count + 1) * sizeof *files);
  size_t total = 0;
  for (size_t i = 0; i < docs->len; i++) {
    files[total] = (MsOverlayFile){ms_string_span(&docs->ptr[i].path), ms_string_span(&docs->ptr[i].text)};
    for (size_t c = 0; c < count; c++) {
      if (ms_span_equal(changed[c].path, files[total].path)) files[total].text = changed[c].text;
    }
    total++;
  }
  for (size_t c = 0; c < count; c++) {
    bool open = false;
    for (size_t i = 0; i < docs->len; i++) open |= ms_span_equal(changed[c].path, ms_string_span(&docs->ptr[i].path));
    if (!open) files[total++] = changed[c];
  }
  out->overlay = files;
  const MsOverlay overlay = {files, total};
  /* A bundled module opened through its `manuscript-stdlib:` URI is checked as that module (see `checkout_std_name`). */
  MsSpan bundled = {0};
  if (!lsp_uri_standard_module(ms_string_span(&doc->uri), &bundled)) bundled = (MsSpan){0};
  const MsLoadOptions options = {.overlay = &overlay, .recover = true, .entry_std_name = bundled};
  (void)ms_checked_input_load_with(out->arena, &out->checked, ms_string_span(&doc->path), MS_INPUT_ANALYSIS, &options);
  if (!out->checked.checked) return;
  const MsCheckProgram *program = &out->checked.program;
  out->resolved = true;
  out->inspections = MS_ARENA_NEW(out->arena, LspInspections);
  out->index = ms_occurrence_index(out->arena, &out->checked.program, &out->written);
  out->paths = MS_ARENA_NEW_ARRAY(out->arena, MsSpan, program->user_modules == 0 ? 1 : program->user_modules);
  for (uint32_t m = 0; m < program->user_modules; m++) {
    const MsSpan name = ms_names_span(program->names, program->modules.ptr[m].file);
    out->paths[m] = lsp_absolute_file(out->arena, out->checked.graph.source_root, name);
    for (size_t g = 0; g < out->checked.graph.count; g++) {
      if (ms_span_equal(out->checked.graph.modules[g].name, name)) out->paths[m] = out->checked.graph.modules[g].path;
    }
  }
}

const MsInspection *lsp_inspection(const LspAnalysis *analysis, bool standard) {
  LspInspections *inspections = analysis->inspections;
  const size_t at = standard ? 1 : 0;
  if (!inspections->done[at]) {
    ms_inspect_collect(analysis->arena, &analysis->checked.program, standard, &inspections->value[at]);
    inspections->done[at] = true;
  }
  return &inspections->value[at];
}

bool lsp_rename_stays_checked(const LspDocList *docs, const LspDoc *doc, const MsOverlayFile *changed, size_t count,
                              MsStrBuild *error) {
  LspAnalysis before;
  lsp_analyze_scan(docs, doc, &before);
  const bool clean = before.resolved && before.checked.findings.len == 0;
  lsp_analysis_release(&before);
  if (!clean) {
    ms_strbuild_printf(error, "rename requires a clean workspace: %.*s", (int)ms_string_length(&doc->path), (const char *)ms_string_span(&doc->path).ptr);
    return false;
  }
  LspAnalysis after;
  lsp_analyze_changed(docs, doc, changed, count, &after);
  const bool kept = after.resolved && after.checked.findings.len == 0;
  if (!kept) {
    const MsSpan message = after.checked.findings.len > 0 ? after.checked.findings.ptr[0].diag.message
                                                         : ms_span_of_text("unknown checking failure");
    ms_strbuild_printf(error, "rename would break %.*s: %.*s", (int)ms_string_length(&doc->path), (const char *)ms_string_span(&doc->path).ptr,
                       (int)message.len, (const char *)message.ptr);
  }
  lsp_analysis_release(&after);
  return kept;
}

void lsp_analysis_release(LspAnalysis *analysis) {
  if (analysis->cached) return;
  if (analysis->inspections != NULL) {
    for (size_t i = 0; i < 2; i++) {
      if (analysis->inspections->done[i]) ms_inspection_free(&analysis->inspections->value[i]);
    }
  }
  ms_checked_input_free(&analysis->checked);
  ms_arena_free(analysis->arena);
  free(analysis->arena);
  free(analysis->overlay);
}

static void append_diagnostic(MsStrBuild *out, bool *first, const LspLines *lines, const LspTokenList *tokens,
                              const Finding *finding) {
  const LspRange range = lsp_diagnostic_range_in(lines, tokens, finding->diag.pos.offset);
  if (!*first) ms_strbuild_append_byte(out, ',');
  *first = false;
  ms_strbuild_printf(out, "{\"range\":{\"start\":{\"line\":%zu,\"character\":%zu},\"end\":{\"line\":%zu,\"character\":%zu}},",
                     range.start.line, range.start.character, range.end.line, range.end.character);
  ms_strbuild_append_text(out, "\"severity\":1,\"source\":\"manuscript\",\"code\":");
  lsp_json_string(out, ms_span_of_text(finding_code(finding, (char[MS_CODE_TEXT]){0})));
  ms_strbuild_append_text(out, ",\"message\":");
  lsp_json_string(out, finding->diag.message);
  ms_strbuild_append_byte(out, '}');
}

/* The diagnostics of `doc` as the elements of a JSON array. */
/* Whether `doc` is the entry file the manifest of its project names. */
static bool is_project_entry(const LspAnalysis *analysis, const LspDoc *doc) {
  const MsSpan root = lsp_project_root(analysis->arena, ms_path_parent(ms_string_span(&doc->path)));
  MsManifest manifest = {0};
  MsProjectError error = {0};
  const MsSpan file = ms_message_format(analysis->arena, "%S/ms.toml", root, (MsSpan){0});
  if (!ms_manifest_read(analysis->arena, file, &manifest, &error)) {
    ms_manifest_free(&manifest);
    return false;
  }
  const bool entry = ms_span_equal(manifest.entry, ms_string_span(&doc->path));
  ms_manifest_free(&manifest);
  return entry;
}

/* Whether `offset` of `file` lies in a declaration the parser kept only after blanking a broken statement. What the
 * checker and the lint rules find there mostly follows from the blanked text (a binding it declared is "unknown",
 * a value it used is "never read"), so the syntax error alone is reported until it is fixed. */
static bool in_recovered(const LspAnalysis *analysis, MsSpan file, size_t offset) {
  if (!analysis->resolved) return false;
  const MsCheckProgram *program = &analysis->checked.program;
  for (uint32_t m = 0; m < program->user_modules; m++) {
    if (!ms_span_equal(analysis->paths[m], file)) continue;
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t r = 0; r < tree->nrecovered; r++) {
      if (offset >= tree->recovered[r].start && offset < tree->recovered[r].end) return true;
    }
  }
  return false;
}

static MsString diagnostics_of(LspDoc *doc, const LspDocList *docs) {
  LspAnalysis analysis;
  lsp_analyze(docs, doc, &analysis);
  /* The files these diagnostics are computed from; unknown when the program did not load. */
  ms_string_release(&doc->deps);
  doc->deps = ms_string_from_span(ms_span_of_text(""));
  if (analysis.resolved) {
    MsStrBuild deps = ms_strbuild_new();
    for (size_t g = 0; g < analysis.checked.graph.count; g++) {
      ms_strbuild_append(&deps, analysis.checked.graph.modules[g].path);
      ms_strbuild_append_byte(&deps, '\n');
    }
    ms_strbuild_append(&deps, ms_string_span(&doc->path));
    ms_strbuild_append_byte(&deps, '\n');
    ms_string_release(&doc->deps);
    doc->deps = ms_strbuild_finish(&deps);
  }
  MsStrBuild out = ms_strbuild_new();
  bool first = true;
  const MsSpan source = ms_string_span(&doc->text);
  LspLines lines;
  lsp_lines_init(&lines, source);
  LspTokenList tokens = {0};
  lsp_scan_tokens(source, &tokens);
  for (size_t i = 0; i < analysis.checked.findings.len; i++) {
    const Finding *finding = &analysis.checked.findings.ptr[i];
    const MsSpan file = lsp_absolute_file(analysis.arena, analysis.checked.graph.source_root, finding->file);
    if (!ms_span_equal(file, ms_string_span(&doc->path))) continue;
    /* One mistake reported at one place is one diagnostic, as `ms check` prints it: an import of a missing file is
     * found once per name it brings in. */
    bool repeated = false;
    for (size_t earlier = 0; earlier < i && !repeated; earlier++) {
      const Finding *other = &analysis.checked.findings.ptr[earlier];
      repeated = other->diag.pos.offset == finding->diag.pos.offset && ms_span_equal(other->diag.message, finding->diag.message) &&
                 ms_span_equal(other->file, finding->file);
    }
    if (repeated) continue;
    if (!ms_cstr_equal(finding->phase, "parse") && in_recovered(&analysis, file, finding->diag.pos.offset)) continue;
    append_diagnostic(&out, &first, &lines, &tokens, finding);
  }
  FindingList entry_findings = {0};
  if (analysis.resolved && analysis.checked.findings.len == 0) {
    /* As `ms check` and `ms build` do once nothing else is wrong: a `main` that is declared must be usable in any file, and
     * the project's entry must declare one. */
    ms_require_main(analysis.arena, &analysis.checked.program, ms_entry_module(&analysis.checked.program, &analysis.checked.graph),
                    !is_project_entry(&analysis, doc), &entry_findings);
  }
  for (size_t i = 0; i < entry_findings.len; i++) append_diagnostic(&out, &first, &lines, &tokens, &entry_findings.ptr[i]);
  finding_list_free(&entry_findings);
  /* The advisories: the lint rules over the checked program, or the lexical ones alone when it did not load. */
  MsLintFindingList lint = {0};
  if (analysis.resolved) {
    ms_lint_modules(analysis.arena, &analysis.checked.program, &analysis.checked.graph.lint, &lint);
  } else {
    ms_lint_source(analysis.arena, ms_string_span(&doc->path), source, &lint);
  }
  for (size_t i = 0; i < lint.len; i++) {
    const MsLintFinding *item = &lint.ptr[i];
    const MsSpan file = lsp_absolute_file(analysis.arena, analysis.checked.graph.source_root, item->file);
    if (!ms_span_equal(file, ms_string_span(&doc->path))) continue;
    if (in_recovered(&analysis, file, item->pos.offset)) continue;
    const LspRange range = lsp_diagnostic_range_in(&lines, &tokens, item->pos.offset);
    if (!first) ms_strbuild_append_byte(&out, ',');
    first = false;
    ms_strbuild_printf(&out,
                       "{\"range\":{\"start\":{\"line\":%zu,\"character\":%zu},\"end\":{\"line\":%zu,\"character\":%zu}},"
                       "\"severity\":%d,\"source\":\"manuscript-lint\",\"code\":",
                       range.start.line, range.start.character, range.end.line, range.end.character,
                       item->severity == MS_LINT_ERROR ? 1 : 2);
    lsp_json_string(&out, ms_span_of_text(item->code));
    ms_strbuild_append_text(&out, ",\"message\":");
    lsp_json_string(&out, item->message);
    ms_strbuild_append_byte(&out, '}');
  }
  ms_lint_finding_list_free(&lint);
  lsp_token_list_free(&tokens);
  lsp_lines_free(&lines);
  lsp_analysis_release(&analysis);
  return ms_strbuild_finish(&out);
}

static void send_diagnostics(MsSpan uri, int64_t version, bool has_version, MsSpan diagnostics,
                             void (*send)(MsStrBuild *message)) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_text(&out, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
  lsp_json_string(&out, uri);
  if (has_version) ms_strbuild_printf(&out, ",\"version\":%lld", (long long)version);
  ms_strbuild_append_text(&out, ",\"diagnostics\":[");
  ms_strbuild_append(&out, diagnostics);
  ms_strbuild_append_text(&out, "]}}");
  send(&out);
}

static int compare_uri(const void *left, const void *right) {
  return ms_span_compare(ms_string_span(&(*(LspDoc *const *)left)->uri), ms_string_span(&(*(LspDoc *const *)right)->uri));
}

void lsp_publish_diagnostics(LspDocList *docs, void (*send)(MsStrBuild *message)) {
  LspDoc **order = docs->len == 0 ? NULL : malloc(docs->len * sizeof *order);
  for (size_t i = 0; i < docs->len; i++) order[i] = &docs->ptr[i];
  if (docs->len > 1) qsort(order, docs->len, sizeof *order, compare_uri);
  for (size_t i = 0; i < docs->len; i++) {
    LspDoc *doc = order[i];
    const bool library = lsp_uri_is_standard_library(ms_string_span(&doc->uri));
    /* A document that reads none of the files changed since the last publish keeps its diagnostics unanalysed. */
    if (!library && !needs_analysis(docs->state, doc)) continue;
    MsString diagnostics = library ? ms_string_from_span(ms_span_of_text("")) : diagnostics_of(doc, docs);
    /* A changed document always republishes (its version moved); the others only when their findings changed. */
    if (doc->dirty || !ms_string_equal(&diagnostics, &doc->published)) {
      send_diagnostics(ms_string_span(&doc->uri), doc->version, true, ms_string_span(&diagnostics), send);
      ms_string_release(&doc->published);
      doc->published = diagnostics;
      doc->dirty = false;
    } else {
      ms_string_release(&diagnostics);
    }
  }
  free(order);
  if (docs->state != NULL) {
    ms_strbuild_clear(&docs->state->changed_files);
    docs->state->everything_changed = false;
  }
}

void lsp_publish_empty(MsSpan uri, void (*send)(MsStrBuild *message)) {
  send_diagnostics(uri, 0, false, ms_span_of_text(""), send);
}

const MsOccurrence *lsp_occurrence_at(const LspAnalysis *analysis, const LspDoc *doc, size_t offset) {
  const MsCheckProgram *program = &analysis->checked.program;
  for (uint32_t m = 0; m < program->user_modules; m++) {
    if (!ms_span_equal(analysis->paths[m], ms_string_span(&doc->path))) continue;
    const MsOccurrence *entry = ms_occurrence_at(program, &analysis->index, m, offset);
    if (entry != NULL) return entry;
  }
  return NULL;
}
