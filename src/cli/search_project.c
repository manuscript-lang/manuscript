/* Owns search_project.h. The project in the working directory is the nearest ancestor `ms.toml` (a workspace root
 * stands for its members) and then every other `.ms` file below its directory, else every `.ms` file below the working
 * directory. Phase 1 scans declarations syntactically in parallel (no typechecking or stdlib load); Phase 2 checks
 * only the roots needed to describe the top `limit` matches (type, doc, effects, and uses). */
#include "cli/search_project.h"

#include <string.h>

#include "base/cstr.h"
#include "base/dir.h"
#include "base/file.h"
#include "base/message.h"
#include "base/parallel.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/project/project.h"
#include "compiler/syntax/parse.h"
#include "tooling/checked_input.h"
#include "tooling/decl_header.h"
#include "tooling/doc_comment.h"
#include "tooling/inspect.h"
#include "tooling/occurrence.h"
#include "tooling/partial.h"

typedef struct Analysis {
  MsArena arena;
  MsSpan root;
  MsCheckedInput checked;
  MsOccurrences index;
  MsInspection inspection;
  bool loaded;
} Analysis;

typedef struct FileItem {
  MsSpan abs_path;
  MsSpan root; /* nearest owning ms.toml, or abs_path itself */
} FileItem;

MS_AVEC(FileItems, file_items, FileItem)

typedef struct Candidate {
  MsSpan root;     /* owning manifest or file */
  MsSpan abs_path; /* the file declaring this symbol */
  MsSpan name;
  Analysis *analysis;
  const MsOccurrence *entry;
  MsSpan path;         /* shown: relative to cwd when below it */
  size_t line, column; /* zero-based; column in UTF-16 units */
  int rank;
  int kind_number; /* LSP symbol kind: type 5, enum 10, interface 11, function 12, constant 14 */
  const char *kind;
  bool is_member;
} Candidate;

MS_AVEC(Candidates, candidates, Candidate)

static bool path_below(MsSpan path, MsSpan dir) {
  return dir.len > 0 && path.len > dir.len + 1 && ms_span_starts_with(path, dir) && path.ptr[dir.len] == '/';
}

static MsSpan shown_path(MsSpan path, MsSpan cwd) {
  return path_below(path, cwd) ? ms_span_of(path.ptr + cwd.len + 1, path.len - cwd.len - 1) : path;
}

/* ---- Phase 1: file discovery and parallel syntactic declaration scan ---- */

static int64_t entry_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsDirEntry *left = (const MsDirEntry *)(const void *)a;
  const MsDirEntry *right = (const MsDirEntry *)(const void *)b;
  return ms_span_compare(ms_string_span(&left->name), ms_string_span(&right->name));
}

static void list_tree(MsArena *arena, MsSpan dir, MsSpan active_manifest, FileItems *files) {
  MsDirEntryList entries = {0};
  if (!ms_dir_list(dir, &entries)) {
    return;
  }
  const MsSpan maybe_manifest = ms_message_format(arena, "%S/ms.toml", dir, (MsSpan){0});
  if (ms_path_kind(maybe_manifest) == MS_PATH_FILE) {
    active_manifest = maybe_manifest;
  }
  ms_sort((uint8_t *)entries.ptr, entries.len, sizeof(MsDirEntry), entry_order, NULL);
  for (size_t i = 0; i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (name.len == 0 || name.ptr[0] == '.') {
      continue;
    }
    const MsSpan path = ms_message_format(arena, "%S/%S", dir, name);
    if (entries.ptr[i].kind == MS_PATH_DIRECTORY) {
      if (!ms_span_is_text(name, "node_modules") && !ms_span_is_text(name, "vendor")) {
        list_tree(arena, path, active_manifest, files);
      }
    } else if (entries.ptr[i].kind == MS_PATH_FILE && name.len > 3 && ms_span_ends_with_text(name, ".ms")) {
      file_items_push(arena, files, (FileItem){.abs_path = path, .root = active_manifest.len > 0 ? active_manifest : path});
    }
  }
  ms_dir_entries_free(&entries);
}

/* The directory of the nearest `ms.toml` at or above `dir`, or an empty span. */
static MsSpan manifest_dir(MsArena *arena, MsSpan dir) {
  while (dir.len > 0) {
    if (ms_path_kind(ms_message_format(arena, "%S/ms.toml", dir, (MsSpan){0})) == MS_PATH_FILE) {
      return dir;
    }
    size_t cut = dir.len;
    while (cut > 0 && dir.ptr[cut - 1] != '/') {
      cut--;
    }
    dir = ms_span_of(dir.ptr, cut > 1 ? cut - 1 : 0);
  }
  return (MsSpan){0};
}

static void classify_decl(const MsDecl *decl, const char **kind, int *kind_number) {
  *kind = "fn";
  *kind_number = 12;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_TYPE:
  case MS_D_ALIAS:
    *kind = "type";
    *kind_number = 5;
    break;
  case MS_D_INTERFACE:
    *kind = "type";
    *kind_number = 11;
    break;
  case MS_D_ENUM:
    *kind = "enum";
    *kind_number = 10;
    break;
  case MS_D_CONST:
    *kind = "const";
    *kind_number = 14;
    break;
  default:
    break;
  }
}

typedef struct WorkerBucket {
  MsArena arena;
  Candidates candidates;
} WorkerBucket;

typedef struct ScanCtx {
  const FileItem *files;
  MsSpan query;
  MsSpan cwd;
  WorkerBucket buckets[MS_PARALLEL_MAX_WORKERS];
} ScanCtx;

static void record_candidate(WorkerBucket *bucket, MsSpan root, MsSpan abs_path, MsSpan cwd, MsSpan source, MsSpan name,
                             size_t offset, int rank, const char *kind, int kind_number, bool is_member) {
  Candidate c = {.root = root,
                 .abs_path = abs_path,
                 .name = ms_arena_copy(&bucket->arena, name),
                 .path = ms_arena_copy(&bucket->arena, shown_path(abs_path, cwd)),
                 .rank = rank,
                 .kind_number = kind_number,
                 .kind = kind,
                 .is_member = is_member};
  ms_source_position(source, offset, &c.line, &c.column);
  candidates_push(&bucket->arena, &bucket->candidates, c);
}

static void scan_method(WorkerBucket *bucket, MsArena *scratch, const MsNames *names, const FileItem *item, MsSpan cwd,
                        MsSpan source, MsSpan query, MsSpan owner, const MsMethod *method) {
  const MsSpan name = ms_names_span(names, method->func.name);
  int rank = ms_symbol_name_rank(scratch, name, query);
  if (owner.len > 0) {
    const MsSpan qualified = ms_message_format(scratch, "%S.%S", owner, name);
    const int qrank = ms_symbol_name_rank(scratch, qualified, query);
    if (qrank >= 0 && (rank < 0 || qrank < rank)) {
      rank = qrank;
    }
  }
  if (rank >= 0) {
    record_candidate(bucket, item->root, item->abs_path, cwd, source, name, method->pos.offset, rank, "fn", 12, true);
  }
}

static void scan_file_worker(void *context, size_t worker, size_t index) {
  ScanCtx *ctx = (ScanCtx *)context;
  WorkerBucket *bucket = &ctx->buckets[worker];
  const FileItem *item = &ctx->files[index];
  MsBytes bytes = {0};
  if (!ms_file_read(item->abs_path, &bytes)) {
    return;
  }
  const MsSpan source = ms_bytes_span(&bytes);
  MsArena scratch = ms_arena_new();
  MsNames names;
  ms_names_init(&names);
  MsModule tree = {0};
  MsDiag diag = {0};
  if (!ms_parse(&scratch, &names, source, &tree, &diag)) {
    MsDiag *diags = NULL;
    size_t ndiags = 0;
    tree = (MsModule){0};
    (void)ms_parse_partial(&scratch, &names, source, &tree, &diags, &ndiags);
  }
  for (uint32_t d = 0; d < tree.ndecls; d++) {
    const MsDecl *decl = tree.decls[d];
    MsName dname = 0;
    if (ms_decl_name(decl, &dname)) {
      const MsSpan name = ms_names_span(&names, dname);
      const int rank = ms_symbol_name_rank(&scratch, name, ctx->query);
      if (rank >= 0) {
        const char *kind = "fn";
        int kind_number = 12;
        classify_decl(decl, &kind, &kind_number);
        /* A non-exported top-level declaration can only be referenced within its own file. */
        const MsSpan root = decl->is_exported ? item->root : item->abs_path;
        record_candidate(bucket, root, item->abs_path, ctx->cwd, source, name, decl->name_pos.offset, rank, kind,
                         kind_number, false);
      }
      if (decl->kind == MS_D_INTERFACE) {
        for (uint32_t m = 0; m < decl->u.iface.methods.len; m++) {
          scan_method(bucket, &scratch, &names, item, ctx->cwd, source, ctx->query, name,
                      decl->u.iface.methods.ptr[m]);
        }
      }
    } else if (decl->kind == MS_D_IMPL) {
      const MsSpan owner = decl->u.impl.receiver != NULL ? ms_names_span(&names, decl->u.impl.receiver->name) : (MsSpan){0};
      for (uint32_t m = 0; m < decl->u.impl.methods.len; m++) {
        scan_method(bucket, &scratch, &names, item, ctx->cwd, source, ctx->query, owner,
                    decl->u.impl.methods.ptr[m]);
      }
    }
  }
  ms_names_free(&names);
  ms_arena_free(&scratch);
  ms_bytes_free(&bytes);
}

static int64_t compare_candidate(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const Candidate *a = (const Candidate *)(const void *)left;
  const Candidate *b = (const Candidate *)(const void *)right;
  if (a->rank != b->rank) {
    return a->rank - b->rank;
  }
  if (a->is_member != b->is_member) {
    return a->is_member ? 1 : -1;
  }
  const int64_t by_name = ms_span_compare(a->name, b->name);
  if (by_name != 0) {
    return by_name;
  }
  if (a->kind_number != b->kind_number) {
    return a->kind_number - b->kind_number;
  }
  const int64_t by_path = ms_span_compare(a->path, b->path);
  if (by_path != 0) {
    return by_path;
  }
  if (a->line != b->line) {
    return a->line < b->line ? -1 : 1;
  }
  return a->column == b->column ? 0 : (a->column < b->column ? -1 : 1);
}

static bool same_place(const Candidate *a, const Candidate *b) {
  return ms_span_equal(a->path, b->path) && a->line == b->line && a->column == b->column &&
         ms_span_equal(a->name, b->name);
}

/* ---- Phase 2: on-demand description of the top `limit` matches ---- */

static MsSpan module_path(const Analysis *a, uint32_t module, MsSpan cwd) {
  const MsCheckProgram *program = &a->checked.program;
  const MsSpan file = ms_names_span(program->names, program->modules.ptr[module].file);
  for (size_t i = 0; i < a->checked.graph.count; i++) {
    if (ms_span_equal(a->checked.graph.modules[i].name, file)) {
      return shown_path(a->checked.graph.modules[i].path, cwd);
    }
  }
  return file;
}

static MsSpan place(MsArena *arena, MsSpan path, size_t line, size_t column) {
  return ms_message_format(arena, "%S:%z:%z", path, line + 1, column + 1);
}

typedef struct Use {
  MsSpan path;
  size_t line, column;
} Use;
MS_AVEC(UseList, use_list, Use)

static int64_t compare_use(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const Use *a = (const Use *)(const void *)left;
  const Use *b = (const Use *)(const void *)right;
  const int64_t by_path = ms_span_compare(a->path, b->path);
  if (by_path != 0) {
    return by_path;
  }
  if (a->line != b->line) {
    return a->line < b->line ? -1 : 1;
  }
  return a->column == b->column ? 0 : (a->column < b->column ? -1 : 1);
}

static MsSpans uses_of(MsArena *arena, const Candidate *c, MsSpan cwd) {
  const Analysis *a = c->analysis;
  UseList found = {0};
  for (size_t i = 0; i < a->index.len; i++) {
    const MsOccurrence *entry = &a->index.ptr[i];
    if (entry == c->entry || !ms_identity_equal(a->checked.program.names, &entry->id, a->checked.program.names, &c->entry->id)) {
      continue;
    }
    Use use = {.path = module_path(a, entry->module, cwd)};
    ms_source_position(a->checked.program.modules.ptr[entry->module].source, entry->offset, &use.line, &use.column);
    if (entry->declaration && ms_span_equal(use.path, c->path) && use.line == c->line && use.column == c->column) {
      continue;
    }
    use_list_push(arena, &found, use);
  }
  if (found.len > 1) {
    ms_sort((uint8_t *)found.ptr, found.len, sizeof(Use), compare_use, NULL);
  }
  MsSpans uses = {0};
  for (size_t i = 0; i < found.len; i++) {
    if (i > 0 && compare_use(NULL, (const uint8_t *)(const void *)&found.ptr[i - 1], (const uint8_t *)(const void *)&found.ptr[i]) == 0) {
      continue;
    }
    ms_spans_push(arena, &uses, place(arena, found.ptr[i].path, found.ptr[i].line, found.ptr[i].column));
  }
  return uses;
}

static MsSpan first_sentence(MsSpan doc) {
  size_t at = 0;
  if (ms_span_find(doc, ms_span_of_text(". "), &at)) {
    return ms_span_of(doc.ptr, at + 1);
  }
  return doc;
}

static MsSpan effects_of(MsArena *arena, const Candidate *c) {
  const MsCheckProgram *program = &c->analysis->checked.program;
  const MsSpan file = ms_names_span(program->names, program->modules.ptr[c->entry->module].file);
  const MsInspection *inspection = &c->analysis->inspection;
  for (size_t i = 0; i < inspection->entities.len; i++) {
    const MsEntity *entity = &inspection->entities.ptr[i];
    if (!ms_span_equal(entity->file, file) || entity->pos.line != c->line + 1 || !ms_span_ends_with(entity->name, c->entry->name)) {
      continue;
    }
    MsStrBuild out = ms_strbuild_new();
    if (entity->effects.len == 0) {
      ms_strbuild_append_text(&out, "effects: pure (ambient authority only)");
    } else {
      ms_strbuild_append_text(&out, "effects: ");
      for (size_t e = 0; e < entity->effects.len; e++) {
        ms_strbuild_append_text(&out, e > 0 ? ", " : "");
        ms_strbuild_append(&out, entity->effects.ptr[e]);
      }
    }
    if (entity->permits.len > 0) {
      ms_strbuild_append_text(&out, "  permits: ");
      for (size_t p = 0; p < entity->permits.len; p++) {
        ms_strbuild_append_text(&out, p > 0 ? ", " : "");
        ms_strbuild_append(&out, entity->permits.ptr[p]);
      }
    }
    return ms_message_take_builder(arena, &out);
  }
  return (MsSpan){0};
}

static MsSymbolMatch describe(MsArena *arena, const Candidate *c, MsSpan cwd) {
  const MsCheckProgram *program = &c->analysis->checked.program;
  MsSymbolMatch match = {.name = ms_arena_copy(arena, c->entry->name),
                         .kind = ms_span_of_text(c->kind),
                         .rank = (size_t)c->rank,
                         .project = true,
                         .is_member = c->is_member,
                         .definition = place(arena, c->path, c->line, c->column)};
  if (c->entry->ty != MS_TY_NONE && !ms_ty_is_invalid(&program->types, c->entry->ty)) {
    const MsSpan header = !ms_cstr_equal(c->kind, "fn")
                              ? (MsSpan){0}
                              : ms_declaration_header(arena, program->modules.ptr[c->entry->module].source, c->entry->offset);
    if (header.len > 0) {
      match.type = header;
      match.effects = effects_of(arena, c);
    } else {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append(&text, c->entry->name);
      ms_strbuild_append_text(&text, " ");
      ms_ty_show(&text, program->names, &program->types, c->entry->ty);
      match.type = ms_arena_copy(arena, ms_strbuild_span(&text));
      ms_strbuild_free(&text);
    }
  }
  match.doc = first_sentence(ms_declaration_comment(arena, program->modules.ptr[c->entry->module].source, c->entry->offset,
                                                    (uint32_t)(c->line + 1)));
  match.uses = uses_of(arena, c, cwd);
  return match;
}

static bool rebind(Candidate *c, Analysis *a, MsSpan cwd) {
  for (size_t i = 0; i < a->index.len; i++) {
    const MsOccurrence *entry = &a->index.ptr[i];
    if (!entry->declaration || !ms_span_equal(entry->name, c->name)) {
      continue;
    }
    size_t line, column;
    ms_source_position(a->checked.program.modules.ptr[entry->module].source, entry->offset, &line, &column);
    if (line == c->line && column == c->column && ms_span_equal(module_path(a, entry->module, cwd), c->path)) {
      c->analysis = a;
      c->entry = entry;
      return true;
    }
  }
  return false;
}

static Analysis *load_cached(Analysis *cache, size_t *cache_len, size_t cache_cap, const MsStdCache *std, MsSpan root) {
  for (size_t i = 0; i < *cache_len; i++) {
    if (ms_span_equal(cache[i].root, root)) {
      return cache[i].loaded ? &cache[i] : NULL;
    }
  }
  if (*cache_len >= cache_cap) {
    return NULL;
  }
  Analysis *a = &cache[(*cache_len)++];
  *a = (Analysis){.arena = ms_arena_new(), .root = root};
  a->checked.std_cache = std;
  a->checked.skip_own = true;
  const MsLoadOptions options = {.tests = true, .project_sources = true, .recover = true};
  (void)ms_checked_input_load_with(&a->arena, &a->checked, root, MS_INPUT_ANALYSIS, &options);
  if (!a->checked.checked) {
    ms_checked_input_free(&a->checked);
    return NULL;
  }
  a->index = ms_occurrence_index(&a->arena, &a->checked.program, NULL);
  ms_inspect_collect(&a->arena, &a->checked.program, false, &a->inspection);
  a->loaded = true;
  return a;
}

MsSymbolMatches ms_search_project_scan(MsArena *arena, MsSpan query, size_t limit, MsProjectScan *scan, size_t *total) {
  MsSymbolMatches matches = {0};
  *scan = (MsProjectScan){0};
  *total = 0;
  MsString current = {0};
  if (!ms_dir_current(&current)) {
    return matches;
  }
  const MsSpan cwd = ms_arena_copy(arena, ms_string_span(&current));
  ms_string_release(&current);
  scan->cwd = cwd;

  const MsSpan root_dir = manifest_dir(arena, cwd);
  const MsSpan scan_dir = root_dir.len > 0 ? root_dir : cwd;
  const MsSpan root_manifest = root_dir.len > 0 ? ms_message_format(arena, "%S/ms.toml", root_dir, (MsSpan){0}) : (MsSpan){0};

  FileItems files = {0};
  list_tree(arena, scan_dir, root_manifest, &files);
  if (files.len == 0) {
    return matches;
  }

  ScanCtx ctx = {.files = files.ptr, .query = query, .cwd = cwd};
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
    ctx.buckets[w].arena = ms_arena_new();
  }
  (void)ms_parallel_for(files.len, 4, scan_file_worker, &ctx);

  Candidates candidates = {0};
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
    for (size_t i = 0; i < ctx.buckets[w].candidates.len; i++) {
      Candidate c = ctx.buckets[w].candidates.ptr[i];
      c.name = ms_arena_copy(arena, c.name);
      c.path = ms_arena_copy(arena, c.path);
      candidates_push(arena, &candidates, c);
    }
    ms_arena_free(&ctx.buckets[w].arena);
  }
  if (candidates.len == 0) {
    return matches;
  }
  if (candidates.len > 1) {
    ms_sort((uint8_t *)candidates.ptr, candidates.len, sizeof(Candidate), compare_candidate, NULL);
  }
  size_t kept = 0;
  for (size_t i = 0; i < candidates.len; i++) {
    if (kept > 0 && same_place(&candidates.ptr[kept - 1], &candidates.ptr[i])) {
      continue;
    }
    candidates.ptr[kept++] = candidates.ptr[i];
  }
  *total = kept;
  scan->candidates = candidates.ptr;
  scan->count = kept;

  const size_t take = kept < limit ? kept : limit;
  for (size_t i = 0; i < take; i++) {
    const Candidate *c = &candidates.ptr[i];
    ms_symbol_matches_push(arena, &matches,
                           (MsSymbolMatch){.name = c->name,
                                           .kind = ms_span_of_text(c->kind),
                                           .definition = place(arena, c->path, c->line, c->column),
                                           .rank = (size_t)c->rank,
                                           .candidate_index = i,
                                           .project = true,
                                           .is_member = c->is_member});
  }
  return matches;
}

void ms_search_project_describe(MsArena *arena, const MsProjectScan *scan, MsSymbolMatch *matches, size_t count) {
  if (scan->candidates == NULL || scan->count == 0 || count == 0) {
    return;
  }
  size_t project_count = 0;
  for (size_t i = 0; i < count; i++) {
    if (matches[i].project && matches[i].candidate_index < scan->count) {
      project_count++;
    }
  }
  if (project_count == 0) {
    return;
  }
  Candidate *candidates = (Candidate *)scan->candidates;
  MsStdCache *std = ms_std_cache_new();
  const size_t cache_cap = project_count * 2;
  Analysis *cache = MS_ARENA_NEW_ARRAY(arena, Analysis, cache_cap);
  size_t cache_len = 0;
  for (size_t i = 0; i < count; i++) {
    if (!matches[i].project || matches[i].candidate_index >= scan->count) {
      continue;
    }
    Candidate *c = &candidates[matches[i].candidate_index];
    Analysis *a = load_cached(cache, &cache_len, cache_cap, std, c->root);
    bool bound = a != NULL && rebind(c, a, scan->cwd);
    if (!bound && !ms_span_equal(c->root, c->abs_path)) {
      a = load_cached(cache, &cache_len, cache_cap, std, c->abs_path);
      bound = a != NULL && rebind(c, a, scan->cwd);
    }
    if (bound) {
      matches[i] = describe(arena, c, scan->cwd);
    }
  }
  for (size_t i = 0; i < cache_len; i++) {
    if (cache[i].loaded) {
      ms_inspection_free(&cache[i].inspection);
      ms_checked_input_free(&cache[i].checked);
    }
    ms_arena_free(&cache[i].arena);
  }
  ms_std_cache_free(std);
}
