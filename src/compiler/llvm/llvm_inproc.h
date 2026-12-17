/* compiler/llvm/llvm_inproc.h: LLVM IR text to optimized IR and to an object or assembly file in this process, through
 * the C API of the bundled shared libLLVM, which is loaded by path when first used. */
#ifndef MS_COMPILER_LLVM_LLVM_INPROC_H
#define MS_COMPILER_LLVM_LLVM_INPROC_H

#include "base/strbuild.h"

/* One LLVM-inlined call frame extracted from DILocation `inlinedAt` chains after optimization. */
typedef struct LlvmInlinedScope {
  uint32_t orig_scope;  /* 1-based scope id before LLVM inlining (from DILocation column) */
  uint32_t parent;      /* 0 or 1-based scope id (either <= scope_base when parent_is_root, or > scope_base) */
  uint32_t call_line;   /* call site line in parent */
  bool parent_is_root;  /* true when parent came from an outermost DILocation (inlinedAt == NULL) */
} LlvmInlinedScope;

typedef struct LlvmSettings {
  MsSpan library;      /* absolute path of the shared libLLVM */
  MsSpan triple;
  MsSpan cpu;          /* the target CPU to schedule and select for (LLVM's -mcpu); empty for the baseline, x86-64 on x86 */
  MsSpan features;     /* LLVM's feature list for that CPU, "+avx2,-sse4a"; empty for the CPU's own */
  const char *pipeline; /* the optimizer's pass pipeline (LLVM's textual syntax); NULL to skip the optimizer */
  bool vectorize;
  bool verify;         /* check the IR after every pass */
  int codegen_level;   /* 0 to 3, the llc -O level */
  bool fast_codegen;   /* a cheaper code generator for Debug builds: the basic register allocator and no machine
                          scheduler. The frames come out the same size. FastISel is not used: it attributes some
                          instructions to other source lines, which changes the lines of a fault trace. */
  bool assembly;       /* write assembly text instead of an object */
  uint32_t scope_base; /* with `assembly`: number of pre-existing unit scopes (0 to skip inlinedAt extraction) */
} LlvmSettings;

typedef struct LlvmBuffer {
  const char *data;
  size_t size;
  void *handle;
  LlvmInlinedScope *scopes; /* heap-allocated (freed by llvm_buffer_free), NULL when nscopes == 0 */
  uint32_t nscopes;
} LlvmBuffer;

/* Loads the library (once) and compiles `ir` (LLVM IR text). On failure `why` holds the message. Safe to call from several threads once
 * `llvm_load` has loaded the library, as long as the compiles running at once use the same `codegen_level` and
 * `fast_codegen`: the code generator's options are process-wide. */
MS_NODISCARD MS_NONNULL bool llvm_compile(const LlvmSettings *settings, MsSpan ir, LlvmBuffer *out, MsStrBuild *why);

/* Loads the library at `path` (once); on failure `why` holds the reason. Call it before compiling from several threads. */
MS_NODISCARD MS_NONNULL bool llvm_load(MsSpan path, MsStrBuild *why);

/* Whether the loaded parser can infer intrinsic declarations from calls. */
bool llvm_infers_intrinsics(void);

/* Appends the name and the feature list of the CPU this process runs on, which `--cpu native` compiles for. */
MS_NODISCARD MS_NONNULL bool llvm_host_cpu(MsSpan library, MsStrBuild *cpu, MsStrBuild *features, MsStrBuild *why);

void llvm_buffer_free(LlvmBuffer *buffer);

#endif
