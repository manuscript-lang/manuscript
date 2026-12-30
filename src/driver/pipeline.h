/* driver/pipeline.h: build driver public API — checked program to native executable, IR, MIR, or faults. */
#ifndef MS_DRIVER_PIPELINE_H
#define MS_DRIVER_PIPELINE_H

#include "base/cache.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/mir/mir_cgu.h"
#include "compiler/project/project.h"

typedef enum MsBuildType { MS_BUILD_DEBUG, MS_BUILD_RELEASE, MS_BUILD_MINSIZEREL, MS_BUILD_RELEASEFAST } MsBuildType;

typedef struct BackendUnit {
  MsStrBuild ir, object, path;
  uint8_t cache_key[MS_CACHE_KEY_LEN];
  bool keyed, has_key, cache_hit, cache_stored;
} BackendUnit;

typedef struct ObjectScratch {
  MsSpan output;
  MsString dir;
} ObjectScratch;

typedef struct BackendOptions {
  bool optimize, verify, verify_final, tests, bench, unchecked, count_ops, profile, llvm_vectorize;
  uint32_t cl_threads, units;
  size_t unit_bytes;
  MsSpan cranelift, llvm, cpu, features, output;
  MsCache *cache;
} BackendOptions;

typedef struct BackendProgram {
  MirModule module;
  MsArena arena;
  MirTableInfo tables;
  MirCguPlan plan;
  BackendUnit *units;
  uint32_t nunits;
  ObjectScratch scratch;
} BackendProgram;

typedef struct MsLinkRequest {
  MsCheckProgram *program;
  uint32_t entry;
  const MsGraph *graph;
  MsSpan source_path, output, cpu;
  MsBuildType build_type;
  const MsSpan *link, *test_names;
  size_t link_count, test_name_count;
  bool static_libc, tests, bench, temporary, count_ops, profile;
} MsLinkRequest;

typedef struct MsLinkCacheRequest {
  const MsGraph *graph;
  MsSpan source_path, output, cpu;
  MsBuildType build_type;
  const MsSpan *link;
  size_t link_count;
  bool static_libc, tests, bench, temporary, count_ops, profile;
} MsLinkCacheRequest;

static inline uint32_t ms_pipeline_graph_entry_index(const MsGraph *graph) {
  if (graph == NULL || graph->count == 0) return 0;
  for (size_t i = 0; i < graph->count; i++) {
    if (ms_span_equal(graph->modules[i].name, graph->entry)) return (uint32_t)i;
  }
  return (uint32_t)(graph->count - 1);
}

static inline MsSpan ms_pipeline_source_path(const MsGraph *graph, uint32_t entry) {
  if (graph == NULL) return ms_span_of(NULL, 0);
  if (graph->project_root.len != 0) return graph->project_root;
  if (entry < graph->count) return graph->modules[entry].path;
  return graph->count > 0 ? graph->modules[0].path : ms_span_of(NULL, 0);
}

void ms_cli_cache_root(MsSpan target_path, MsStrBuild *out);
MS_NODISCARD bool ms_pipeline_probe_test_names(const MsLinkCacheRequest *request, MsArena *arena, MsSpanList *out_tests);
bool ms_pipeline_try_link_cached(const MsLinkCacheRequest *request, MsSpan *error);
bool ms_pipeline_link(const MsLinkRequest *request, MsSpan *error);
BackendOptions ms_pipeline_backend_options(const MsLinkRequest *request);

bool ms_backend_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, BackendProgram *out, MsStrBuild *why);
void ms_backend_program_free(BackendProgram *program);
bool ms_backend_ir(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MsStrBuild *ir, MsStrBuild *why);
bool ms_backend_mir(MsCheckProgram *program, uint32_t entry_module, bool optimize, bool tests, MsStrBuild *out, MsStrBuild *why);
bool ms_backend_faults(MsCheckProgram *program, uint32_t entry_module, bool tests, MsSpan only, MsStrBuild *out, MsStrBuild *why);
bool ms_backend_lean(MsCheckProgram *program, uint32_t entry_module, MsSpan only, MsStrBuild *out, MsStrBuild *why);

#ifdef _WIN32
#define MS_TEMP_PROGRAM "%S/program.exe"
#else
#define MS_TEMP_PROGRAM "%S/program"
#endif

#endif
