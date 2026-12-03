/* Owns the in-process LLVM calls (see llvm_inproc.h). */
#include "compiler/llvm/llvm_inproc.h"

#include "base/dylib.h"
#include "base/ostext.h"
#include "abi/fault.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
  X(void, LLVMInstallFatalErrorHandler, (void (*)(const char *)))                                                   \
  X(Ref, LLVMGetFirstFunction, (Ref))                                                                                \
  X(Ref, LLVMGetNextFunction, (Ref))                                                                                 \
  X(Ref, LLVMGetFirstBasicBlock, (Ref))                                                                              \
  X(Ref, LLVMGetNextBasicBlock, (Ref))                                                                               \
  X(Ref, LLVMGetFirstInstruction, (Ref))                                                                             \
  X(Ref, LLVMGetNextInstruction, (Ref))                                                                              \
  X(int, LLVMGetInstructionOpcode, (Ref))                                                                            \
  X(Ref, LLVMGetCalledValue, (Ref))                                                                                  \
  X(Ref, LLVMIsAInlineAsm, (Ref))                                                                                    \
  X(int, LLVMIsDeclaration, (Ref))                                                                                   \
  X(const char *, LLVMGetValueName2, (Ref, size_t *))                                                                \
  X(Ref, LLVMGetStringAttributeAtIndex, (Ref, unsigned, const char *, unsigned))                                     \
  X(const char *, LLVMGetStringAttributeValue, (Ref, unsigned *))                                                    \
  X(Ref, LLVMGetSubprogram, (Ref))                                                                                   \
  X(Ref, LLVMInstructionGetDebugLoc, (Ref))                                                                          \
  X(unsigned, LLVMDILocationGetLine, (Ref))                                                                          \
  X(Ref, LLVMDILocationGetScope, (Ref))                                                                              \
  X(Ref, LLVMDILocationGetInlinedAt, (Ref))                                                                          \
  X(Ref, LLVMCreateBuilderInContext, (Ref))                                                                          \
  X(void, LLVMDisposeBuilder, (Ref))                                                                                 \
  X(void, LLVMPositionBuilderBefore, (Ref, Ref))                                                                     \
  X(void, LLVMPositionBuilderAtEnd, (Ref, Ref))                                                                      \
  X(Ref, LLVMVoidTypeInContext, (Ref))                                                                               \
  X(Ref, LLVMFunctionType, (Ref, Ref *, unsigned, int))                                                              \
  X(Ref, LLVMGetInlineAsm, (Ref, const char *, size_t, const char *, size_t, int, int, int, int))                    \
  X(Ref, LLVMBuildCall2, (Ref, Ref, Ref, Ref *, unsigned, const char *))                                             \
  X(Ref, LLVMBuildRetVoid, (Ref))                                                                                    \
  X(Ref, LLVMAddFunction, (Ref, const char *, Ref))                                                                  \
  X(Ref, LLVMAppendBasicBlockInContext, (Ref, Ref, const char *))                                                    \
  X(void, LLVMAppendModuleInlineAsm, (Ref, const char *, size_t))

typedef struct Api {
#define X(ret, name, args) ret(*name) args;
  LLVM_FUNCTIONS(X)
#undef X
  void (*init[5])(void); /* the host target's TargetInfo, Target, TargetMC, AsmPrinter and AsmParser */
  bool ready;
} Api;

static Api api;

#if defined(__x86_64__) || defined(_M_X64)
#define TARGET_NAME "X86"
#define TARGET_CPU "x86-64"
#else
#define TARGET_NAME "AArch64"
#define TARGET_CPU ""
#endif

/* LLVM reports an internal error (an assertion, an out-of-memory, a bad option) by calling this and then aborting.
 * `ms` reports it as its own internal error, with the exit status of a fault, instead of a bare LLVM abort. */
static void fatal_error(const char *message) {
  fprintf(stderr, "internal compiler error: LLVM: %s\nThis is a bug in ms, not in your program. Please report it at "
                  "https://github.com/manuscript-lang/manuscript/issues with the code that triggers it.\n", message);
  exit(MS_EXIT_ABORT);
}

static bool load(MsSpan path, MsStrBuild *why) {
  if (api.ready) {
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
  api.LLVMInstallFatalErrorHandler(fatal_error);
  for (int index = 0; index < 5; index++) {
    api.init[index]();
  }
#if defined(__x86_64__) || defined(_M_X64)
  const char *const options[] = {"ms", "-align-loops=32"};
  api.LLVMParseCommandLineOptions(2, options, NULL);
#endif
  api.ready = true;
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

bool llvm_load(MsSpan path, MsStrBuild *why) { return load(path, why); }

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
      const char *options[4] = {"ms"};
      int count = 1;
      /* Level 0 takes only the fast register allocator. */
      options[count++] = settings->codegen_level == 0 ? "-regalloc=fast"
                         : settings->fast_codegen     ? "-regalloc=basic"
                                                      : "-regalloc=greedy";
      options[count++] = settings->fast_codegen ? "-enable-misched=0" : "-enable-misched=1";
      options[count++] = "-dse-memoryssa-walklimit=10"; /* DSE's default memory-walk limit makes one huge generated function (60k lines in the YAML parser) cost 4 s of a 15 s optimizer run; 10 takes 15% off the module's optimizer time and leaves the suite's binaries unchanged */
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

/* ---- the fault tables of a program LLVM inlined ----
 *
 * The runtime names the frames of a fault from tables of code addresses (runtime/core/frames.h). When LLVM may inline,
 * the compiler cannot write them: it does not know which calls survive or where they land. A function that carries the
 * string attributes `ms-name`, `ms-file` and `ms-line` takes part. Before the optimizer runs, those attributes are
 * read into `Funcs`, because inlining can delete a function whose name a frame still needs. After it, every call
 * that has a debug location gets a marker, an inline-asm label that adds a line entry, and the scopes come from the
 * location's `inlinedAt` chain: an inlined callee becomes a scope entry, so the trace still shows each function. The
 * tables are written as module assembly, which defines `ms_tables`. */

typedef struct PtrMap {
  const void **keys;
  uint32_t *values;
  size_t cap; /* a power of two, or 0 */
  size_t len;
} PtrMap;

static size_t ptr_slot(const PtrMap *map, const void *key) {
  uintptr_t hash = (uintptr_t)key;
  hash ^= hash >> 33;
  hash *= (uintptr_t)0xff51afd7ed558ccdULL;
  hash ^= hash >> 29;
  size_t at = (size_t)hash & (map->cap - 1);
  while (map->keys[at] != NULL && map->keys[at] != key) {
    at = (at + 1) & (map->cap - 1);
  }
  return at;
}

static bool ptr_get(const PtrMap *map, const void *key, uint32_t *value) {
  if (map->cap == 0) {
    return false;
  }
  const size_t at = ptr_slot(map, key);
  if (map->keys[at] == NULL) {
    return false;
  }
  *value = map->values[at];
  return true;
}

static void ptr_put(PtrMap *map, const void *key, uint32_t value) {
  if ((map->len + 1) * 2 > map->cap) {
    PtrMap bigger = {.cap = map->cap == 0 ? 64 : map->cap * 2};
    bigger.keys = calloc(bigger.cap, sizeof *bigger.keys);
    bigger.values = calloc(bigger.cap, sizeof *bigger.values);
    for (size_t at = 0; at < map->cap; at++) {
      if (map->keys[at] != NULL) {
        const size_t to = ptr_slot(&bigger, map->keys[at]);
        bigger.keys[to] = map->keys[at];
        bigger.values[to] = map->values[at];
        bigger.len++;
      }
    }
    free(map->keys);
    free(map->values);
    *map = bigger;
  }
  const size_t at = ptr_slot(map, key);
  if (map->keys[at] == NULL) {
    map->len++;
  }
  map->keys[at] = key;
  map->values[at] = value;
}

static void ptr_free(PtrMap *map) {
  free(map->keys);
  free(map->values);
  *map = (PtrMap){0};
}

/* A function that takes part: its source name and place, and the debug-info node its locations name. */
typedef struct TraceFunc {
  Ref function;
  Ref subprogram;
  uint32_t size;
  uint32_t name; /* offsets in the strings blob */
  uint32_t file;
  uint32_t line;
} TraceFunc;

typedef struct TraceScope {
  uint32_t name;
  uint32_t file;
  uint32_t parent;
  uint32_t call_line;
} TraceScope;

typedef struct Trace {
  MsStrBuild strings;     /* the blob, NUL after each name; offset 0 is the empty name */
  TraceFunc *funcs;
  size_t func_count;
  size_t func_cap;
  PtrMap by_subprogram;   /* subprogram -> 1 + index in funcs */
  PtrMap by_function;     /* function -> 1 + index in funcs */
  PtrMap scope_of;        /* inlinedAt location -> 1 + index in scopes */
  TraceScope *scopes;
  size_t scope_count;
  size_t scope_cap;
  uint32_t markers;
} Trace;

static uint32_t trace_string(Trace *trace, const char *text, size_t length) {
  /* The blob is read by the runtime, not searched, so a repeated name costs only its bytes. */
  const uint32_t at = (uint32_t)ms_strbuild_span(&trace->strings).len;
  ms_strbuild_append(&trace->strings, ms_span_of((const uint8_t *)text, length));
  ms_strbuild_append_byte(&trace->strings, 0);
  return at;
}

static const char *function_attribute(Ref function, const char *name, unsigned *length) {
  Ref attribute = api.LLVMGetStringAttributeAtIndex(function, (unsigned)-1, name, (unsigned)strlen(name));
  return attribute == NULL ? NULL : api.LLVMGetStringAttributeValue(attribute, length);
}

/* Reads the functions that take part. */
static void trace_collect(Trace *trace, Ref module) {
  ms_strbuild_append_byte(&trace->strings, 0);
  for (Ref function = api.LLVMGetFirstFunction(module); function != NULL; function = api.LLVMGetNextFunction(function)) {
    unsigned name_len = 0, file_len = 0, line_len = 0;
    const char *name = function_attribute(function, "ms-name", &name_len);
    const char *file = function_attribute(function, "ms-file", &file_len);
    const char *line = function_attribute(function, "ms-line", &line_len);
    if (name == NULL || file == NULL || line == NULL || api.LLVMIsDeclaration(function)) {
      continue;
    }
    if (trace->func_count == trace->func_cap) {
      trace->func_cap = trace->func_cap == 0 ? 256 : trace->func_cap * 2;
      trace->funcs = realloc(trace->funcs, trace->func_cap * sizeof *trace->funcs);
    }
    char digits[16] = {0};
    memcpy(digits, line, line_len < 15 ? line_len : 15);
    unsigned size_len = 0;
    const char *size = function_attribute(function, "ms-size", &size_len);
    char size_digits[16] = {0};
    if (size != NULL) {
      memcpy(size_digits, size, size_len < 15 ? size_len : 15);
    }
    TraceFunc *entry = &trace->funcs[trace->func_count];
    entry->function = function;
    entry->subprogram = api.LLVMGetSubprogram(function);
    entry->size = size != NULL ? (uint32_t)strtoul(size_digits, NULL, 10) : 1048576;
    entry->name = trace_string(trace, name, name_len);
    entry->file = trace_string(trace, file, file_len);
    entry->line = (uint32_t)strtoul(digits, NULL, 10);
    if (entry->subprogram != NULL) {
      ptr_put(&trace->by_subprogram, entry->subprogram, (uint32_t)trace->func_count + 1);
    }
    ptr_put(&trace->by_function, function, (uint32_t)trace->func_count + 1);
    trace->func_count++;
  }
}

/* The scope of an inlined call: `at` is the location of the call in the caller, `callee` the subprogram inlined. */
static uint32_t trace_scope(Trace *trace, Ref at, Ref callee) {
  uint32_t known = 0;
  if (ptr_get(&trace->scope_of, at, &known)) {
    return known;
  }
  uint32_t found = 0;
  const bool have = ptr_get(&trace->by_subprogram, callee, &found);
  Ref outer = api.LLVMDILocationGetInlinedAt(at);
  const uint32_t parent = outer == NULL ? 0 : trace_scope(trace, outer, api.LLVMDILocationGetScope(at));
  if (trace->scope_count == trace->scope_cap) {
    trace->scope_cap = trace->scope_cap == 0 ? 64 : trace->scope_cap * 2;
    trace->scopes = realloc(trace->scopes, trace->scope_cap * sizeof *trace->scopes);
  }
  const TraceFunc *func = have && found > 0 ? &trace->funcs[found - 1] : NULL;
  trace->scopes[trace->scope_count] = (TraceScope){.name = func != NULL ? func->name : 0,
                                                   .file = func != NULL ? func->file : UINT32_MAX,
                                                   .parent = parent,
                                                   .call_line = api.LLVMDILocationGetLine(at)};
  trace->scope_count++;
  ptr_put(&trace->scope_of, at, (uint32_t)trace->scope_count);
  return (uint32_t)trace->scope_count;
}

typedef enum TraceFormat { TRACE_ELF, TRACE_MACHO, TRACE_COFF } TraceFormat;

/* The directive that switches to the table section `name`. */
static void trace_section(MsStrBuild *out, TraceFormat format, const char *name) {
  if (format == TRACE_MACHO) {
    ms_strbuild_printf(out, ".pushsection __DATA,__%s,regular\n", name);
  } else if (format == TRACE_COFF) {
    ms_strbuild_printf(out, ".pushsection %s,\"dw\"\n", name);
  } else {
    ms_strbuild_printf(out, ".pushsection %s,\"aw\"\n", name);
  }
}

/* A marker before the call `call`: a label, the line entry and its scope, in sections the end of the module reads. */
static void trace_mark(Trace *trace, Ref context, Ref builder, Ref marker_type, TraceFormat format, Ref call, Ref loc) {
  Ref scope = api.LLVMDILocationGetScope(loc);
  Ref inlined = api.LLVMDILocationGetInlinedAt(loc);
  const uint32_t scope_id = inlined == NULL ? 0 : trace_scope(trace, inlined, scope);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "1:\n");
  trace_section(&text, format, "ms_lines");
  ms_strbuild_printf(&text, ".quad 1b\n.long %u, 4294967295\n.popsection\n", api.LLVMDILocationGetLine(loc));
  trace_section(&text, format, "ms_line_scopes");
  ms_strbuild_printf(&text, ".long %u\n.popsection\n", scope_id);
  const MsSpan body = ms_strbuild_span(&text);
  Ref asm_value = api.LLVMGetInlineAsm(marker_type, (const char *)body.ptr, body.len, "", 0, 1, 0, 0, 0);
  api.LLVMPositionBuilderBefore(builder, call);
  (void)api.LLVMBuildCall2(builder, marker_type, asm_value, NULL, 0, "");
  ms_strbuild_free(&text);
  (void)context;
  trace->markers++;
}

enum { LLVM_OPCODE_CALL = 45 };

static bool is_traced_call(Ref instruction) {
  if (api.LLVMGetInstructionOpcode(instruction) != LLVM_OPCODE_CALL) {
    return false;
  }
  Ref callee = api.LLVMGetCalledValue(instruction);
  if (callee == NULL || api.LLVMIsAInlineAsm(callee) != NULL) {
    return false;
  }
  size_t length = 0;
  const char *name = api.LLVMGetValueName2(callee, &length);
  return !(length >= 5 && memcmp(name, "llvm.", 5) == 0);
}

/* Marks every call of the functions that take part. */
static void trace_mark_calls(Trace *trace, Ref context, Ref module, TraceFormat format) {
  Ref builder = api.LLVMCreateBuilderInContext(context);
  Ref marker_type = api.LLVMFunctionType(api.LLVMVoidTypeInContext(context), NULL, 0, 0);
  for (Ref function = api.LLVMGetFirstFunction(module); function != NULL; function = api.LLVMGetNextFunction(function)) {
    unsigned length = 0;
    if (api.LLVMIsDeclaration(function) || function_attribute(function, "ms-name", &length) == NULL) {
      continue;
    }
    for (Ref block = api.LLVMGetFirstBasicBlock(function); block != NULL; block = api.LLVMGetNextBasicBlock(block)) {
      Ref instruction = api.LLVMGetFirstInstruction(block);
      while (instruction != NULL) {
        Ref next = api.LLVMGetNextInstruction(instruction);
        Ref loc = is_traced_call(instruction) ? api.LLVMInstructionGetDebugLoc(instruction) : NULL;
        if (loc != NULL && getenv("MS_TRACE_NOMARK") == NULL) {
          trace_mark(trace, context, builder, marker_type, format, instruction, loc);
        }
        instruction = next;
      }
    }
  }
  api.LLVMDisposeBuilder(builder);
}

/* The symbol of a function as the assembler spells it. */
static void trace_symbol(MsStrBuild *out, TraceFormat format, const char *name, size_t length) {
  ms_strbuild_append_text(out, "\"");
  if (format == TRACE_MACHO) {
    ms_strbuild_append_byte(out, '_');
  }
  ms_strbuild_append(out, ms_span_of((const uint8_t *)name, length));
  ms_strbuild_append_text(out, "\"");
}

/* The module assembly: the start labels of the two marker sections, and the strings, scopes and functions. */
static void trace_start(MsStrBuild *out, TraceFormat format) {
  trace_section(out, format, "ms_lines");
  ms_strbuild_append_text(out, ".p2align 3\n.Lms_lines_start:\n.popsection\n");
  trace_section(out, format, "ms_line_scopes");
  ms_strbuild_append_text(out, ".p2align 2\n.Lms_line_scopes_start:\n.popsection\n");
}

/* The function that ends the marker sections and defines `ms_tables`. It is added last, so its assembly follows
 * every marker's. */
static void trace_finish(Trace *trace, Ref context, Ref module, TraceFormat format) {
  MsStrBuild text = ms_strbuild_new();
  trace_section(&text, format, "ms_lines");
  ms_strbuild_append_text(&text, ".Lms_lines_end:\n.popsection\n");
  /* The data: strings, scopes, function entries, the table block and the set that names it. */
  if (format == TRACE_MACHO) {
    ms_strbuild_append_text(&text, ".pushsection __DATA,__const\n");
  } else if (format == TRACE_COFF) {
    ms_strbuild_append_text(&text, ".pushsection .rdata,\"dr\"\n");
  } else {
    ms_strbuild_append_text(&text, ".pushsection .data.rel.ro.ms_tables,\"aw\"\n");
  }
  ms_strbuild_append_text(&text, ".p2align 3\n.Lms_strings:\n");
  const MsSpan blob = ms_strbuild_span(&trace->strings);
  for (size_t at = 0; at < blob.len; at++) {
    ms_strbuild_printf(&text, "%s%u", at % 32 == 0 ? "\n.byte " : ",", (unsigned)blob.ptr[at]);
  }
  ms_strbuild_append_text(&text, "\n");
  ms_strbuild_append_text(&text, ".p2align 3\n.Lms_scopes:\n");
  for (size_t at = 0; at < trace->scope_count; at++) {
    const TraceScope *scope = &trace->scopes[at];
    ms_strbuild_printf(&text, ".long %u, %u, %u, %u\n", scope->name, scope->file, scope->parent, scope->call_line);
  }
  ms_strbuild_append_text(&text, ".p2align 3\n.Lms_funcs:\n");
  size_t emitted = 0;
  for (Ref function = api.LLVMGetFirstFunction(module); function != NULL; function = api.LLVMGetNextFunction(function)) {
    uint32_t found = 0;
    if (api.LLVMIsDeclaration(function) || !ptr_get(&trace->by_function, function, &found)) {
      continue;
    }
    size_t length = 0;
    const char *name = api.LLVMGetValueName2(function, &length);
    const TraceFunc *func = &trace->funcs[found - 1];
    ms_strbuild_append_text(&text, ".quad ");
    trace_symbol(&text, format, name, length);
    ms_strbuild_printf(&text, "\n.long %u, %u, %u, %u\n", func->size, func->name, func->file, func->line);
    emitted++;
  }
  ms_strbuild_printf(&text, ".p2align 3\n.Lms_unit:\n.long %d, 0\n.quad .Lms_funcs, %zu, .Lms_lines_start\n",
                     trace->scope_count > 0 ? 3 : 2, emitted);
  ms_strbuild_append_text(&text, ".quad (.Lms_lines_end - .Lms_lines_start) / 16, .Lms_strings\n");
  ms_strbuild_printf(&text, ".quad %zu, .Lms_line_scopes_start, .Lms_scopes, %zu\n", blob.len, trace->scope_count);
  const char *symbol = format == TRACE_MACHO ? "_ms_tables" : "ms_tables";
  ms_strbuild_printf(&text, ".globl %s\n.p2align 3\n%s:\n.long 4, 1\n.quad .Lms_unit\n.popsection\n", symbol, symbol);
  const MsSpan body = ms_strbuild_span(&text);
  Ref marker_type = api.LLVMFunctionType(api.LLVMVoidTypeInContext(context), NULL, 0, 0);
  Ref end = api.LLVMAddFunction(module, "ms_trace_end", marker_type);
  Ref block = api.LLVMAppendBasicBlockInContext(context, end, "entry");
  Ref builder = api.LLVMCreateBuilderInContext(context);
  api.LLVMPositionBuilderAtEnd(builder, block);
  Ref asm_value = api.LLVMGetInlineAsm(marker_type, (const char *)body.ptr, body.len, "", 0, 1, 0, 0, 0);
  (void)api.LLVMBuildCall2(builder, marker_type, asm_value, NULL, 0, "");
  (void)api.LLVMBuildRetVoid(builder);
  api.LLVMDisposeBuilder(builder);
  ms_strbuild_free(&text);
}

static void trace_free(Trace *trace) {
  ms_strbuild_free(&trace->strings);
  free(trace->funcs);
  free(trace->scopes);
  ptr_free(&trace->by_subprogram);
  ptr_free(&trace->by_function);
  ptr_free(&trace->scope_of);
}

static TraceFormat trace_format(MsSpan triple) {
  size_t at = 0;
  if (ms_span_find(triple, ms_span_of_text("apple"), &at) || ms_span_find(triple, ms_span_of_text("darwin"), &at)) {
    return TRACE_MACHO;
  }
  if (ms_span_find(triple, ms_span_of_text("windows"), &at)) {
    return TRACE_COFF;
  }
  return TRACE_ELF;
}


static bool module_has_trace(Ref module) {
  for (Ref function = api.LLVMGetFirstFunction(module); function != NULL; function = api.LLVMGetNextFunction(function)) {
    unsigned length = 0;
    if (function_attribute(function, "ms-name", &length) != NULL) {
      return true;
    }
  }
  return false;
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
    machine = api.LLVMCreateTargetMachine(target, triple_text, TARGET_CPU, "", settings->codegen_level,
                                          2 /* PIC */, 0);
    Ref layout = api.LLVMCreateTargetDataLayout(machine);
    api.LLVMSetModuleDataLayout(module, layout);
    api.LLVMDisposeTargetData(layout);
    api.LLVMSetTarget(module, triple_text);
  }
  Trace trace = {.strings = ms_strbuild_new()};
  const bool traced = ok && settings->pipeline != NULL && module_has_trace(module);
  if (traced) {
    trace_collect(&trace, module);
  }
  if (ok && settings->pipeline != NULL) {
    Ref pass_options = api.LLVMCreatePassBuilderOptions();
    api.LLVMPassBuilderOptionsSetVerifyEach(pass_options, settings->verify);
    api.LLVMPassBuilderOptionsSetLoopVectorization(pass_options, settings->vectorize);
    api.LLVMPassBuilderOptionsSetSLPVectorization(pass_options, settings->vectorize);
    Ref error = api.LLVMRunPasses(module, settings->pipeline, machine, pass_options);
    api.LLVMDisposePassBuilderOptions(pass_options);
    if (error != NULL) {
      ok = message_failure(api.LLVMGetErrorMessage(error), "optimizer failed", why);
    }
  }
  if (ok && traced) {
    const TraceFormat format = trace_format(settings->triple);
    MsStrBuild start = ms_strbuild_new();
    trace_start(&start, format);
    api.LLVMAppendModuleInlineAsm(module, (const char *)ms_strbuild_span(&start).ptr, ms_strbuild_span(&start).len);
    ms_strbuild_free(&start);
    trace_mark_calls(&trace, context, module, format);
    trace_finish(&trace, context, module, format);
  }
  trace_free(&trace);
  Ref buffer = NULL;
  if (ok) {
    message = NULL;
    if (api.LLVMTargetMachineEmitToMemoryBuffer(machine, module, settings->assembly ? 0 : 1, &message, &buffer)) {
      ok = message_failure(message, "code generation failed", why);
    }
  }
  if (ok) {
    *out = (LlvmBuffer){.data = api.LLVMGetBufferStart(buffer), .size = api.LLVMGetBufferSize(buffer), .handle = buffer};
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

void llvm_buffer_free(LlvmBuffer *buffer) {
  if (buffer->handle != NULL) {
    api.LLVMDisposeMemoryBuffer(buffer->handle);
  }
  *buffer = (LlvmBuffer){0};
}
