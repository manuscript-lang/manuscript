/* compiler/project/project.h: module graph, bundled stdlib sources, and project loading. */
#ifndef MS_PROJECT_H
#define MS_PROJECT_H

#include "base/arena.h"
#include "base/intern.h"
#include "base/safe.h"
#include "base/sha256.h"
#include "compiler/project/lint_config.h"
#include "compiler/syntax/ast.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/pos.h"

typedef enum MsProjectErrorKind { MS_PERR_NONE, MS_PERR_PATH, MS_PERR_MESSAGE, MS_PERR_MANIFEST } MsProjectErrorKind;
typedef struct MsProjectError {
  MsProjectErrorKind kind; MsSpan op, path; int os_error;
  MsSpan message, file; MsPos position; MsCode code;
} MsProjectError;

MsSpan ms_project_error_text(MsArena *arena, const MsProjectError *error);

typedef struct MsOverlayFile { MsSpan path, text; } MsOverlayFile;
typedef struct MsOverlay { const MsOverlayFile *files; size_t count; } MsOverlay;

typedef struct MsStdSource { MsSpan name, text; const MsBodyRange *bodies; const size_t *nbodies; } MsStdSource;

const MsStdSource *ms_std_sources(size_t *count);
MS_NODISCARD bool ms_std_source_find(MsSpan name, MsStdSource *out);
void ms_std_path(MsStrBuild *out, MsSpan name);
MS_NODISCARD bool ms_std_source_listed(MsSpan name);
size_t ms_target_suffixes(const char *suffixes[3]);

enum { MS_NO_MODULE = -1 };
typedef enum MsGraphPhase { MS_GRAPH_PARSE, MS_GRAPH_RESOLUTION } MsGraphPhase;
typedef struct MsGraphDiag { MsSpan file; MsGraphPhase phase; MsDiag diag; } MsGraphDiag;

typedef struct MsSourceFile {
  MsSpan text; MsArena *keep; MsModule tree;
  bool parsed, hashed, generated; uint8_t digest[MS_SHA256_HEX_LEN];
} MsSourceFile;

const uint8_t *ms_source_file_digest(MsSourceFile *file);

typedef struct MsSources MsSources;
MS_NODISCARD MsSources *ms_sources_new(const MsNames *base);
void ms_sources_free(MsSources *sources);
MsNames *ms_sources_names(MsSources *sources);

typedef struct MsGraphModule {
  MsSpan name, path, source; MsSourceFile *file;
  bool missing; MsSpan std_name; MsModule syntax;
  const int32_t *targets; bool deferred_parse;
} MsGraphModule;

typedef struct MsGraphPackage {
  MsSpan prefix, spec; const MsSpan *effects; size_t effect_count; bool member;
} MsGraphPackage;

typedef struct MsGraph {
  MsGraphModule *modules; size_t count;
  MsGraphDiag *diagnostics; size_t diagnostic_count;
  MsSpan entry, source_root, project_root, configuration, manifest_file;
  MsPos manifest_position;
  MsGraphPackage *packages; size_t package_count;
  const MsSpan *effects; size_t effect_count;
  const MsSpan *link_files; size_t link_count;
  MsLintConfig lint; bool library, deferred_parse, has_effects;
  MsParsePartialFn partial;
} MsGraph;

typedef struct MsLoadOptions {
  bool tests, project_sources;
  const MsOverlay *overlay;
  MsSpan entry_std_name;
  MsParsePartialFn partial;
  bool recover, imports_only;
  const MsSpan *extra_files; size_t extra_count;
  MsSources *sources;
} MsLoadOptions;

void ms_project_load(MsArena *arena, MsNames *names, MsSpan filename, const MsLoadOptions *options, MsGraph *out);
void ms_project_finish_parse(MsArena *arena, MsNames *names, MsGraph *graph);
bool ms_project_skips_name(MsSpan name);
MsSpan ms_project_nested_hint(MsArena *arena, MsSpan dir);
MS_NODISCARD bool ms_project_format_files(MsArena *arena, MsSpan target, MsSpanList *paths, MsProjectError *error);
MS_NODISCARD bool ms_project_workspace_members(MsArena *arena, MsSpan target, MsSpanList *manifests, bool *found, MsProjectError *error);
MsSpan ms_project_quote(MsArena *arena, MsSpan text);

#endif
