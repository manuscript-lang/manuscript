/* Owns the in-process LLVM calls (see llvm_inproc.h). */
#include "compiler/llvm/llvm_inproc.h"

#include "base/alloc.h"
#include "base/dylib.h"
#include "base/list.h"
#include "base/map.h"
#include "base/ostext.h"
#include "abi/fault.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

typedef void *Ref;

/* The C API functions used, resolved by name from the loaded library. */
#define LLVM_FUNCTIONS(X)                                                                                            \
  X(Ref, LLVMContextCreate, (void))                                                                                  \
  X(void, LLVMContextDispose, (Ref))                                                                                 \
  X(Ref, LLVMCreateMemoryBufferWithMemoryRangeCopy, (const char *, size_t, const char *))                            \
  X(int, LLVMParseIRInContext, (Ref, Ref, Ref *, char **))                                                           \
  X(unsigned, LLVMGetNamedMetadataNumOperands, (Ref, const char *))                                                  \
  X(void, LLVMDisposeModule, (Ref))                                                                                  \
  X(void, LLVMDisposeMessage, (char *))                                                                              \
  X(char *, LLVMGetHostCPUName, (void))                                                                              \
  X(char *, LLVMGetHostCPUFeatures, (void))                                                                          \
  X(int, LLVMGetTargetFromTriple, (const char *, Ref *, char **))                                                    \
  X(Ref, LLVMCreateTargetMachine, (Ref, const char *, const char *, const char *, int, int, int))                   \
  X(void, LLVMDisposeTargetMachine, (Ref))                                                                           \
  X(Ref, LLVMCreateTargetDataLayout, (Ref))                                                                          \
  X(void, LLVMSetModuleDataLayout, (Ref, Ref))                                                                       \
  X(void, LLVMDisposeTargetData, (Ref))                                                                              \
  X(void, LLVMSetTarget, (Ref, const char *))                                                                        \
  X(Ref, LLVMCreatePassBuilderOptions, (void))                                                                       \
  X(void, LLVMPassBuilderOptionsSetVerifyEach, (Ref, int))                                                           \
  X(void, LLVMPassBuilderOptionsSetLoopVectorization, (Ref, int))                                                    \
  X(void, LLVMPassBuilderOptionsSetSLPVectorization, (Ref, int))                                                     \
  X(void, LLVMDisposePassBuilderOptions, (Ref))                                                                      \
  X(Ref, LLVMRunPasses, (Ref, const char *, Ref, Ref))                                                               \
  X(char *, LLVMGetErrorMessage, (Ref))                                                                              \
  X(void, LLVMDisposeErrorMessage, (char *))                                                                         \
  X(int, LLVMTargetMachineEmitToMemoryBuffer, (Ref, Ref, int, char **, Ref *))                                       \
  X(const char *, LLVMGetBufferStart, (Ref))                                                                         \
  X(size_t, LLVMGetBufferSize, (Ref))                                                                                \
  X(void, LLVMDisposeMemoryBuffer, (Ref))                                                                            \
  X(void, LLVMParseCommandLineOptions, (int, const char *const *, const char *))                                    \
  X(void, LLVMInstallFatalErrorHandler, (void (*)(const char *)))                                                    \
  X(Ref, LLVMGetFirstFunction, (Ref))                                                                                \
  X(Ref, LLVMGetNextFunction, (Ref))                                                                                 \
  X(Ref, LLVMGetFirstBasicBlock, (Ref))                                                                              \
  X(Ref, LLVMGetNextBasicBlock, (Ref))                                                                               \
  X(Ref, LLVMGetFirstInstruction, (Ref))                                                                             \
  X(Ref, LLVMGetNextInstruction, (Ref))                                                                              \
  X(Ref, LLVMInstructionGetDebugLoc, (Ref))                                                                          \
  X(void, LLVMInstructionSetDebugLoc, (Ref, Ref))                                                                    \
  X(unsigned, LLVMDILocationGetLine, (Ref))                                                                          \
  X(unsigned, LLVMDILocationGetColumn, (Ref))                                                                        \
  X(Ref, LLVMDILocationGetScope, (Ref))                                                                              \
  X(Ref, LLVMDILocationGetInlinedAt, (Ref))                                                                          \
  X(Ref, LLVMDIBuilderCreateDebugLocation, (Ref, unsigned, unsigned, Ref, Ref))

typedef struct Api {
#define X(ret, name, args) ret(*name) args;
  LLVM_FUNCTIONS(X)
#undef X
  void (*init[5])(void); /* the host target's TargetInfo, Target, TargetMC, AsmPrinter and AsmParser */
  bool implicit_intrinsics;
  atomic_bool ready;
} Api;

static Api api;

#if defined(__x86_64__) || defined(_M_X64)
#define TARGET_NAME "X86"
#define BASELINE_CPU "x86-64"
#else
#define TARGET_NAME "AArch64"
#define BASELINE_CPU ""
#endif

/* LLVM reports an internal error (an assertion, an out-of-memory, a bad option) by calling this and then aborting.
 * `ms` reports it as its own internal error, with the exit status of a fault, instead of a bare LLVM abort. */
static void fatal_error(const char *message) {
  fprintf(stderr, "internal compiler error: LLVM: %s\nThis is a bug in ms, not in your program. Please report it at "
                  "https://github.com/manuscript-lang/manuscript/issues with the code that triggers it.\n", message);
  exit(MS_EXIT_ABORT);
}

static bool load(MsSpan path, MsStrBuild *why) {
  if (atomic_load_explicit(&api.ready, memory_order_acquire)) {
    return true;
  }
  static MsDylib library; /* stays loaded: the process compiles one program */
  if (!ms_dylib_open(path, &library, why)) {
    return false;
  }
  const char *missing = NULL;
#define X(ret, name, args)                                                                                           \
  api.name = (ret(*) args)ms_dylib_symbol(&library, #name);                                                               \
  if (api.name == NULL && missing == NULL) {                                                                         \
    missing = #name;                                                                                                 \
  }
  LLVM_FUNCTIONS(X)
#undef X
  static const char *const parts[5] = {"TargetInfo", "Target", "TargetMC", "AsmPrinter", "AsmParser"};
  for (int index = 0; index < 5; index++) {
    MsStrBuild name = ms_strbuild_new();
    ms_strbuild_append_text(&name, "LLVMInitialize" TARGET_NAME);
    ms_strbuild_append_text(&name, parts[index]);
    MsOsText symbol = ms_os_text_new(ms_strbuild_span(&name));
    api.init[index] = (void (*)(void))ms_dylib_symbol(&library, symbol.ptr);
    ms_os_text_free(&symbol);
    ms_strbuild_free(&name);
    if (api.init[index] == NULL && missing == NULL) {
      missing = parts[index];
    }
  }
  if (missing != NULL) {
    ms_strbuild_append_text(why, "libLLVM lacks ");
    ms_strbuild_append_text(why, missing);
    return false;
  }
  /* Older MS_LLVM overrides require declarations even for known intrinsics. */
  typedef void (*GetVersion)(unsigned *, unsigned *, unsigned *);
  GetVersion version = (GetVersion)ms_dylib_symbol(&library, "LLVMGetVersion");
  unsigned major = 0, minor = 0, patch = 0;
  if (version != NULL) version(&major, &minor, &patch);
  api.implicit_intrinsics = major >= 19;
  api.LLVMInstallFatalErrorHandler(fatal_error);
  for (int index = 0; index < 5; index++) {
    api.init[index]();
  }
#if defined(__x86_64__) || defined(_M_X64)
  const char *const options[] = {"ms", "-align-loops=32"};
  api.LLVMParseCommandLineOptions(2, options, NULL);
#endif
  atomic_store_explicit(&api.ready, true, memory_order_release);
  return true;
}

static bool message_failure(char *message, const char *what, MsStrBuild *why) {
  ms_strbuild_append_text(why, what);
  if (message != NULL) {
    ms_strbuild_append_text(why, ": ");
    ms_strbuild_append_text(why, message);
    api.LLVMDisposeMessage(message);
  }
  return false;
}

static bool error_failure(Ref error, const char *what, MsStrBuild *why) {
  char *message = api.LLVMGetErrorMessage(error);
  ms_strbuild_append_text(why, what);
  if (message != NULL) {
    ms_strbuild_append_text(why, ": ");
    ms_strbuild_append_text(why, message);
    api.LLVMDisposeErrorMessage(message);
  }
  return false;
}

bool llvm_load(MsSpan path, MsStrBuild *why) { return load(path, why); }

bool llvm_infers_intrinsics(void) {
  return atomic_load_explicit(&api.ready, memory_order_acquire) && api.implicit_intrinsics;
}

/* LLVM's code generator reads its choices from process-wide options, and compiles of several modules may run at once:
 * active compiles share the current option set concurrently, and a change waits until no compile is in flight. */
static atomic_flag options_lock = ATOMIC_FLAG_INIT;
static int options_applied = -1;
static uint32_t options_active = 0;

static void acquire_options(const LlvmSettings *settings) {
  const int wanted = settings->codegen_level * 2 + (settings->fast_codegen ? 1 : 0);
  for (;;) {
    while (atomic_flag_test_and_set_explicit(&options_lock, memory_order_acquire)) {
    }
    if (options_applied == wanted) {
      options_active++;
      atomic_flag_clear_explicit(&options_lock, memory_order_release);
      return;
    }
    if (options_active == 0) {
      const char *options[5] = {"ms"};
      int count = 1;
      /* Level 0 takes only the fast register allocator. */
      options[count++] = settings->codegen_level == 0 ? "-regalloc=fast"
                         : settings->fast_codegen     ? "-regalloc=basic"
                                                      : "-regalloc=greedy";
      options[count++] = settings->fast_codegen ? "-enable-misched=0" : "-enable-misched=1";
      options[count++] = "-dse-memoryssa-walklimit=10"; /* DSE's default memory-walk limit makes one huge generated function (60k lines in the YAML parser) cost 4 s of a 15 s optimizer run; 10 takes 15% off the module's optimizer time and leaves the suite's binaries unchanged */
      /* SimplifyCFG folds two loop exits that reach one block into a single `or` exit (`for x in xs { if x == t { return } }`
       * inlined into a caller that adds the result), and that exit has no exact trip count, so the loop is never unrolled
       * (2.5x slower than the same loop called directly). A branch-fold cost limit of 0 stops SimplifyCFG from merging conditions into one branch; it applies at every codegen level. */
      options[count++] = "-simplifycfg-branch-fold-threshold=0";
      api.LLVMParseCommandLineOptions(count, options, NULL);
      options_applied = wanted;
      options_active = 1;
      atomic_flag_clear_explicit(&options_lock, memory_order_release);
      return;
    }
    atomic_flag_clear_explicit(&options_lock, memory_order_release);
  }
}

static void release_options(void) {
  while (atomic_flag_test_and_set_explicit(&options_lock, memory_order_acquire)) {
  }
  options_active--;
  atomic_flag_clear_explicit(&options_lock, memory_order_release);
}

/* Reads a module from IR text. The text parser consumes the buffer. */
static bool parse_module(Ref context, MsSpan input, Ref *module, MsStrBuild *why) {
  Ref buffer = api.LLVMCreateMemoryBufferWithMemoryRangeCopy((const char *)input.ptr, input.len, "program");
  char *message = NULL;
  if (api.LLVMParseIRInContext(context, buffer, module, &message)) {
    return message_failure(message, "cannot parse the IR", why);
  }
  /* LLVM strips the debug info of a module whose metadata is invalid, without a word; the fault tables then lose their
   * lines. A module that names a compile unit must still have it after the parse. */
  size_t unit_at = 0;
  if (ms_span_find(input, ms_span_of_text("!llvm.dbg.cu"), &unit_at) &&
      api.LLVMGetNamedMetadataNumOperands(*module, "llvm.dbg.cu") == 0) {
    return message_failure(NULL, "the IR's debug info is invalid and LLVM dropped it (see the IR with `ms build --emit ir`)", why);
  }
  return true;
}

/* ---- inlinedAt scope extraction after LLVM optimization ---- */

MS_LIST_DEFINE(LlvmScopeList, llvm_scope_list, LlvmInlinedScope)

static uint64_t scope_key_hash(const LlvmInlinedScope *k) {
  const uint64_t h = ((uint64_t)k->orig_scope << 32) ^ ((uint64_t)k->parent << 16) ^ (uint64_t)k->call_line ^
                     (k->parent_is_root ? 1u : 0u);
  return ms_hash_int(h);
}

static bool scope_key_eq(const LlvmInlinedScope *a, const LlvmInlinedScope *b) {
  return a->orig_scope == b->orig_scope && a->parent == b->parent && a->call_line == b->call_line &&
         a->parent_is_root == b->parent_is_root;
}

MS_MAP_DEFINE(LlvmScopeMap, llvm_scope_map, LlvmInlinedScope, uint32_t, scope_key_hash, scope_key_eq)

typedef struct ScopeTable {
  uint32_t scope_base;
  LlvmScopeList scopes;
  LlvmScopeMap map;
} ScopeTable;

static Ref skip_zero_locs(Ref loc) {
  while (loc != NULL && api.LLVMDILocationGetLine(loc) == 0) {
    Ref next = api.LLVMDILocationGetInlinedAt(loc);
    if (next == NULL) break;
    loc = next;
  }
  return loc;
}

static uint32_t intern_inlined_loc(ScopeTable *t, Ref loc) {
  Ref at = skip_zero_locs(api.LLVMDILocationGetInlinedAt(loc));
  if (at == NULL || api.LLVMDILocationGetLine(at) == 0) return 0;
  const uint32_t orig = api.LLVMDILocationGetColumn(loc);
  const uint32_t call_line = api.LLVMDILocationGetLine(at);
  Ref above = skip_zero_locs(api.LLVMDILocationGetInlinedAt(at));
  const bool parent_is_root = above == NULL || api.LLVMDILocationGetLine(above) == 0;
  const uint32_t parent = parent_is_root ? api.LLVMDILocationGetColumn(at) : intern_inlined_loc(t, at);
  if (orig == 0 || (!parent_is_root && parent == 0)) return 0;
  const LlvmInlinedScope key = {
      .orig_scope = orig, .parent = parent, .call_line = call_line, .parent_is_root = parent_is_root};
  const uint32_t *found = llvm_scope_map_get(&t->map, key);
  if (found != NULL) return *found;
  /* DWARF `.loc` column is 16-bit (0..65535); stop interning once saturated so column never wraps. */
  if (t->scope_base + (uint32_t)t->scopes.len >= UINT16_MAX) return 0;
  llvm_scope_list_push(&t->scopes, key);
  const uint32_t sid = t->scope_base + (uint32_t)t->scopes.len;
  llvm_scope_map_put(&t->map, key, sid);
  return sid;
}

static void extract_inlined_scopes(Ref context, Ref module, uint32_t scope_base, LlvmInlinedScope **out_scopes,
                                   uint32_t *out_nscopes) {
  ScopeTable tab = {.scope_base = scope_base};
  for (Ref fn = api.LLVMGetFirstFunction(module); fn != NULL; fn = api.LLVMGetNextFunction(fn)) {
    for (Ref bb = api.LLVMGetFirstBasicBlock(fn); bb != NULL; bb = api.LLVMGetNextBasicBlock(bb)) {
      for (Ref inst = api.LLVMGetFirstInstruction(bb); inst != NULL; inst = api.LLVMGetNextInstruction(inst)) {
        Ref loc = api.LLVMInstructionGetDebugLoc(inst);
        if (loc == NULL) continue;
        Ref real = skip_zero_locs(loc);
        Ref at = skip_zero_locs(api.LLVMDILocationGetInlinedAt(real));
        if (at == NULL || api.LLVMDILocationGetLine(at) == 0) {
          if (real != loc) api.LLVMInstructionSetDebugLoc(inst, real);
          continue;
        }
        const uint32_t sid = intern_inlined_loc(&tab, real);
        Ref updated = api.LLVMDIBuilderCreateDebugLocation(context, api.LLVMDILocationGetLine(real), sid,
                                                           api.LLVMDILocationGetScope(real), at);
        api.LLVMInstructionSetDebugLoc(inst, updated);
      }
    }
  }
  llvm_scope_map_free(&tab.map);
  *out_scopes = tab.scopes.ptr;
  *out_nscopes = (uint32_t)tab.scopes.len;
}

bool llvm_compile(const LlvmSettings *settings, MsSpan ir, LlvmBuffer *out, MsStrBuild *why) {
  if (!load(settings->library, why)) {
    return false;
  }
  acquire_options(settings);
  MsOsText triple = ms_os_text_new(settings->triple);
  char *triple_text = triple.ptr;
  char *message = NULL;
  Ref target = NULL;
  bool ok = true;
  if (api.LLVMGetTargetFromTriple(triple_text, &target, &message)) {
    ok = message_failure(message, "unknown target", why);
  }
  Ref context = api.LLVMContextCreate();
  Ref module = NULL;
  Ref machine = NULL;
  if (ok) {
    ok = parse_module(context, ir, &module, why);
  }
  if (ok) {
    MsOsText cpu = ms_os_text_new(settings->cpu), features = ms_os_text_new(settings->features);
    machine = api.LLVMCreateTargetMachine(target, triple_text, settings->cpu.len > 0 ? cpu.ptr : BASELINE_CPU,
                                          features.ptr, settings->codegen_level, 2 /* PIC */, 0);
    ms_os_text_free(&cpu);
    ms_os_text_free(&features);
    Ref layout = api.LLVMCreateTargetDataLayout(machine);
    api.LLVMSetModuleDataLayout(module, layout);
    api.LLVMDisposeTargetData(layout);
    api.LLVMSetTarget(module, triple_text);
  }
  if (ok && settings->pipeline != NULL) {
    Ref pass_options = api.LLVMCreatePassBuilderOptions();
    api.LLVMPassBuilderOptionsSetVerifyEach(pass_options, settings->verify);
    api.LLVMPassBuilderOptionsSetLoopVectorization(pass_options, settings->vectorize);
    api.LLVMPassBuilderOptionsSetSLPVectorization(pass_options, settings->vectorize);
    Ref error = api.LLVMRunPasses(module, settings->pipeline, machine, pass_options);
    api.LLVMDisposePassBuilderOptions(pass_options);
    if (error != NULL) {
      ok = error_failure(error, "optimizer failed", why);
    }
  }
  LlvmInlinedScope *inlined_scopes = NULL;
  uint32_t ninlined_scopes = 0;
  if (ok && settings->assembly && settings->scope_base != 0) {
    extract_inlined_scopes(context, module, settings->scope_base, &inlined_scopes, &ninlined_scopes);
  }
  Ref buffer = NULL;
  if (ok) {
    message = NULL;
    if (api.LLVMTargetMachineEmitToMemoryBuffer(machine, module, settings->assembly ? 0 : 1, &message, &buffer)) {
      ok = message_failure(message, "code generation failed", why);
    }
  }
  if (ok) {
    *out = (LlvmBuffer){.data = api.LLVMGetBufferStart(buffer),
                        .size = api.LLVMGetBufferSize(buffer),
                        .handle = buffer,
                        .scopes = inlined_scopes,
                        .nscopes = ninlined_scopes};
  } else {
    ms_free(inlined_scopes);
  }
  if (machine != NULL) {
    api.LLVMDisposeTargetMachine(machine);
  }
  if (module != NULL) {
    api.LLVMDisposeModule(module);
  }
  api.LLVMContextDispose(context);
  ms_os_text_free(&triple);
  release_options();
  return ok;
}

bool llvm_host_cpu(MsSpan library, MsStrBuild *cpu, MsStrBuild *features, MsStrBuild *why) {
  if (!load(library, why)) {
    return false;
  }
  char *name = api.LLVMGetHostCPUName(), *list = api.LLVMGetHostCPUFeatures();
  ms_strbuild_append_text(cpu, name);
  ms_strbuild_append_text(features, list);
  api.LLVMDisposeMessage(name);
  api.LLVMDisposeMessage(list);
  return true;
}

void llvm_buffer_free(LlvmBuffer *buffer) {
  if (buffer->handle != NULL) {
    api.LLVMDisposeMemoryBuffer(buffer->handle);
  }
  ms_free(buffer->scopes);
  *buffer = (LlvmBuffer){0};
}
