/* lsp/lsp_analysis.h: the open documents of a language-server session and what the checker says about them. */
#ifndef MS_LSP_LSP_ANALYSIS_H
#define MS_LSP_LSP_ANALYSIS_H

#include "base/list.h"
#include "base/arena.h"
#include "base/string.h"
#include "tooling/checked_input.h"
#include "compiler/project/project.h"
#include "tooling/inspect.h"
#include "tooling/occurrence.h"
#include "base/strbuild.h"

/* The file name prefix of the stand-in a bundled module is checked as (in the temporary directory). */
#define LSP_BUNDLED_PREFIX "ms-stdlib-"

/* What `ms_inspect_collect` found, computed on the first hover that needs it and shared by every copy of an analysis:
 * collecting walks the whole program, so doing it per hover made a hover in a large file take seconds. */
typedef struct LspInspections {
  bool done[2]; /* [0]: the user's modules, [1]: with the bundled ones */
  MsInspection value[2];
} LspInspections;

typedef struct LspDoc {
  MsString uri, path, text;
  int64_t version;
  bool dirty;         /* changed since its diagnostics were last sent */
  MsString published; /* the diagnostics last sent, as JSON, to send only changes */
  MsString deps;      /* the files its last diagnostics were computed from, one path per line; empty when unknown */
} LspDoc;

typedef struct LspAnalysisState LspAnalysisState;

/* Open documents of one server session. `state` holds the session's analysis cache, change tracker, and parsed
 * stdlib cache (initialised with `lsp_docs_init`, released with `lsp_docs_free`); lightweight document trackers
 * such as the supervisor leave `state` NULL. */
typedef struct LspDocList {
  LspDoc *ptr;
  size_t len, cap;
  LspAnalysisState *state;
} LspDocList;

void lsp_docs_init(LspDocList *docs);
void lsp_docs_free(LspDocList *docs);

/* Session-owned cache slot for bundled standard-library import suggestions (released by lsp_docs_free). */
void *lsp_docs_bundled_imports(const LspDocList *docs);
bool lsp_docs_set_bundled_imports(const LspDocList *docs, void *data, void (*release)(void *));

/* What the checker established about one open document and the files it imports. Initialise with lsp_analyze and end with
 * lsp_analysis_release; the open documents must not change in between. */
typedef struct LspAnalysis {
  MsArena *arena;      /* shared by every copy of a cached analysis */
  bool cached;         /* the analysis belongs to the cache: releasing it keeps it */
  MsCheckedInput checked;
  MsOccurrences index; /* empty unless `resolved` */
  MsWrittenTypes written;
  MsSpan *paths;       /* the file of each user module of the program */
  void *overlay;       /* the open documents' text, as the loader reads it */
  bool resolved;       /* the program was checked, with or without diagnostics */
  LspInspections *inspections; /* in `arena`; set with `resolved` */
} LspAnalysis;

/* The inspection of the analysed program, collected once; with `standard` the bundled modules are listed too. */
const MsInspection *lsp_inspection(const LspAnalysis *analysis, bool standard);

/* Checks `doc` as the entry of its own graph, with every open document's text in place of disk. The latest result is kept
 * until an open document's text changes, so successive requests share one check. */
void lsp_analyze(const LspDocList *docs, const LspDoc *doc, LspAnalysis *out);

/* The analysis of another file while the caller still reads an earlier one: a cached analysis when there is one, else an
 * analysis of its own that does not enter the cache. Entering it could evict, and free, the analysis the caller holds.
 * End with lsp_analysis_release. */
void lsp_analyze_scan(const LspDocList *docs, const LspDoc *doc, LspAnalysis *out);
/* The same with `count` files of `changed` taking the place of the open documents' text (or of disk). */
void lsp_analyze_changed(const LspDocList *docs, const LspDoc *doc, const MsOverlayFile *changed, size_t count,
                         LspAnalysis *out);
/* Whether the workspace of `doc` checks cleanly and still does with `changed` applied; else says why in `error`. */
bool lsp_rename_stays_checked(const LspDocList *docs, const LspDoc *doc, const MsOverlayFile *changed, size_t count,
                              MsStrBuild *error);
void lsp_analysis_release(LspAnalysis *analysis);
/* The first occurrence whose name covers the byte `offset` of `doc`, or NULL. */
const MsOccurrence *lsp_occurrence_at(const LspAnalysis *analysis, const LspDoc *doc, size_t offset);

/* Forgets the cached analysis: a file changed on disk. Open documents' edits need no call; their versions key the cache. */
void lsp_analysis_invalidate(LspDocList *docs);

/* The file `path` of a checked module's name as the editor spells it: absolute. */
MsSpan lsp_absolute_file(MsArena *arena, MsSpan source_root, MsSpan file);

/* The URI an editor opened `path` under, else its `file:` URI; copied into `arena`. */
MsSpan lsp_path_uri(const LspDocList *docs, MsArena *arena, MsSpan path);

/* Canonicalizes `path` (or its parent directory if it does not yet exist) to its real path. */
void lsp_canonicalize_path(MsStrBuild *path);

LspDoc *lsp_doc_find(const LspDocList *docs, MsSpan uri);
/* Stores the document, replacing an earlier version. */
void lsp_doc_set(LspDocList *docs, MsSpan uri, int64_t version, MsSpan text);
void lsp_doc_remove(LspDocList *docs, MsSpan uri);

/* Sends `textDocument/publishDiagnostics` for each open document whose diagnostics changed since they were last sent,
 * in URI order. `send` takes ownership of the message. */
void lsp_publish_diagnostics(LspDocList *docs, void (*send)(MsStrBuild *message));
/* Sends an empty set for a closed document. */
void lsp_publish_empty(MsSpan uri, void (*send)(MsStrBuild *message));

#endif
