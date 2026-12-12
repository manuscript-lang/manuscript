/* compiler/emit/emit.h: MIR to LLVM IR text.
 *
 * The emitter reads a finished MirModule and writes one LLVM module as text, which the object step hands to the
 * loaded LLVM library. A function it cannot write is reported by name and reason in `why`. */
#ifndef MS_COMPILER_EMIT_EMIT_H
#define MS_COMPILER_EMIT_EMIT_H

#include "base/strbuild.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/mir/mir.h"
#include "compiler/mirdata/mir_cgu.h"
#include "compiler/mirdata/mir_data.h"

typedef struct EmitOptions {
  bool places;     /* tag each instruction with its source line for the fault tables */
  uint32_t wide_leaves; /* a value of more leaves than this lives in a stack cell; 0 for never */
  bool poison_slots;    /* fill a shared stack cell with 0xDD where its occupant is last read (MS_POISON_SLOTS) */
  uint32_t units;       /* 0: auto-split; 1: single-unit; >=2 with zero unit_bytes: force CGU split */
  size_t unit_bytes;    /* when non-zero with units >= 2, use the auto-split size threshold */
} EmitOptions;

/* The LLVM target triple of the machine the emitter runs on (the one the program is built for); empty when this
 * host is not supported. */
MsSpan emit_host_triple(void);
/* Whether the program is built for Windows, whose stack walk needs unwind data for every function. */
bool emit_host_windows(void);

/* Writes the module's functions, its static data (`data`, NULL for none), its declarations and its debug metadata
 * into `out` (a new builder). False when some function could not be written; `why` then lists one `name: reason` line
 * per function. */
bool emit_module(const MirModule *module, const MirData *data, const EmitOptions *options, MsStrBuild *out,
                 MsStrBuild *why);

/* True when a multi-file LLVM program is large enough to split into per-file CGUs (above ~128 KiB of function IR);
 * smaller programs keep a single `internal`-linkage unit so LLVM IPSCCP specialization stays intact. */
bool emit_should_split_llvm(const MirModule *module, const EmitOptions *options);

/* Writes one self-contained LLVM IR unit for `cgu` into `out` (with unit-local debug metadata, only referenced
 * declarations/data, and C `main` when `cgu->defines_main`). */
bool emit_cgu(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi, const EmitOptions *options,
              MsStrBuild *out, MsStrBuild *why);

/* Appends the C `main(argc, argv)` that hands the entry function to the runtime (`msrt_start`). With `tables`
 * the runtime gets `@ms_tables`, the block the asm tables step appends to the assembly; without it, null and
 * traces have no function or line names. */
void emit_entry_main(const MirModule *module, bool tables, MsStrBuild *out);

/* Computes the purity hint (`1` pure, `0` impure) for every function `0..module->funcs.len-1` once across the module,
 * matching what `emit_cgu` attaches as LLVM `willreturn nofree nosync memory(none)`. */
void emit_compute_purity(const MirModule *module, uint32_t wide_leaves, uint8_t *out_pure);

/* The DIFile source name `emit_cgu` uses when `!multi`. */
MsSpan emit_module_source_name(const MirModule *module);

typedef struct ObjectOptions {
  MsSpan llvm;      /* the shared libLLVM to compile with, loaded by llvm_load */
  bool speed;       /* optimize: -O3; otherwise the IR goes straight to the code generator at -O0 */
  bool vectorize;   /* with `speed`: allow LLVM's loop and SLP vectorizers */
  bool verify;      /* check the IR after every pass */
  MsSpan cpu;       /* LlvmSettings.cpu and .features: the machine the object is for; empty for the baseline */
  MsSpan features;
  const MirModule *module;        /* with `tables`: the renamed module (mir_name_symbols) */
  const MirCgu *cgu;              /* self-contained per-file CGU */
  const MirTableInfo *tables;     /* NULL for no fault tables; the program then needs emit_entry_main(tables=true) */
} ObjectOptions;

/* What phase one of a module leaves for phase two: the assembly it generated. */
typedef struct ObjectCode {
  const char *data;
  size_t size;
  void *handle;
  LlvmInlinedScope *scopes;
  uint32_t nscopes;
} ObjectCode;

/* Releases what link_generate left in `code` (link_finish does it itself). */
void link_discard(ObjectCode *code);

/* The same in two phases, so the modules of one program can run each phase at once on several threads. LLVM's code
 * generator reads process-wide options (a different register allocator for each phase), so every module must finish
 * link_generate before any starts link_finish. Without fault tables link_generate writes `object` and link_finish
 * has nothing to do; with them link_generate stops at assembly, and link_finish adds the tables and writes `object`. */
MS_NODISCARD MS_NONNULL bool link_generate(const ObjectOptions *options, MsSpan ir, MsSpan object, ObjectCode *code,
                                           MsStrBuild *why);
MS_NODISCARD MS_NONNULL bool link_finish(const ObjectOptions *options, MsSpan object, ObjectCode *code, MsStrBuild *why);

/* Assembles a tiny object file defining `ms_tables` (`MsTableSet` ABI 4) referencing every CGU's table symbol. */
MS_NODISCARD MS_NONNULL bool link_emit_tables_set(MsSpan llvm, const MsSpan *table_symbols, uint32_t count,
                                                  MsSpan object, MsStrBuild *why);

#endif
