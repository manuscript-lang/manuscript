/* compiler/emit/emit.h: MIR to LLVM IR text.
 *
 * The emitter reads a finished MirModule and writes one LLVM module as text, which the object step hands to the
 * loaded LLVM library. A function it cannot write is reported by name and reason in `why`. */
#ifndef MS_COMPILER_EMIT_EMIT_H
#define MS_COMPILER_EMIT_EMIT_H

#include "base/strbuild.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_cgu.h"
#include "compiler/mir/mir_data.h"

typedef struct EmitOptions {
  bool places;     /* tag each instruction with its source line for the fault tables */
  uint32_t wide_leaves; /* a value of more leaves than this lives in a stack cell; 0 for never */
  bool wide_hide;       /* keep those cells out of LLVM's reach (volatile leaf loads, an opaque `asm`) */
  bool poison_slots;    /* fill a shared stack cell with 0xDD where its occupant is last read (MS_POISON_SLOTS) */
  uint32_t units;       /* the most modules to write (at least 1; at most EMIT_MAX_UNITS) */
  size_t unit_bytes;    /* with `units` above 1: function text each module has at least, so a small program stays one */
} EmitOptions;

enum { EMIT_MAX_UNITS = 16 };

/* The LLVM target triple of the machine the emitter runs on (the one the program is built for); empty when this
 * host is not supported. */
MsSpan emit_host_triple(void);
/* Whether the program is built for Windows, whose stack walk needs unwind data for every function. */
bool emit_host_windows(void);

/* Writes the module's functions, its static data (`data`, NULL for none), its declarations and its debug metadata
 * into `out[0]` (a new builder). With `options->units` above 1 and enough function text, the functions are cut into
 * consecutive runs of about equal size, one LLVM module each: `out[1]` and up are new builders the caller frees, `*units`
 * says how many there are. Every function has a hidden or exported symbol, so a module declares what another
 * defines; unit 0 holds the static data and the others declare it. False when some function could not be written;
 * `why` then lists one `name: reason` line per function. */
bool emit_module(const MirModule *module, const MirData *data, const MirGlue *glue, const EmitOptions *options,
                 MsStrBuild *out, uint32_t *units, MsStrBuild *why);

/* True when a multi-file LLVM program is large enough to split into per-file CGUs (above ~128 KiB of function IR);
 * smaller programs keep a single `internal`-linkage unit so LLVM IPSCCP specialization stays intact. */
bool emit_should_split_llvm(const MirModule *module, const EmitOptions *options);

/* Writes one self-contained LLVM IR unit for `cgu` into `out` (with unit-local debug metadata, only referenced
 * declarations/data, and C `main` when `cgu->defines_main`). */
bool emit_cgu(const MirModule *module, const MirData *data, const MirGlue *glue, const MirCgu *cgu, bool multi,
              const EmitOptions *options, MsStrBuild *out, MsStrBuild *why);

/* Appends the C `main(argc, argv)` that hands the entry function to the runtime (`msrt_start`). With `tables`
 * the runtime gets `@ms_tables`, the block the asm tables step appends to the assembly; without it, null and
 * traces have no function or line names. */
void emit_entry_main(const MirModule *module, bool tables, MsStrBuild *out);

/* Computes the purity hint (`1` pure, `0` impure) for every function `0..module->funcs.len-1` once across the module,
 * matching what `emit_cgu` attaches as LLVM `willreturn nofree nosync memory(none)`. */
void emit_compute_purity(const MirModule *module, uint32_t wide_leaves, uint8_t *out_pure);

/* The DIFile source name `emit_cgu` uses when `!multi`. */
MsSpan emit_module_source_name(const MirModule *module);

#endif
