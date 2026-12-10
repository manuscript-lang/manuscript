/* cli/backend.h: the back end as one call: a checked program in, its units (LLVM IR or Cranelift objects) out. */
#ifndef MS_CLI_BACKEND_H
#define MS_CLI_BACKEND_H

#include "cli/objects.h"
#include "compiler/check/program.h"
#include "compiler/mir/mir_cgu.h"

typedef struct BackendOptions {
  bool optimize; /* run the MIR optimiser; only `ms build --emit mir` leaves it off, to show the MIR before it */
  bool verify;   /* verify the module after every pass of the pipeline */
  bool verify_final; /* verify it once, when the passes are done (cheaper than `verify`) */
  bool tests;    /* start at the test entry (ms_lower_tests) instead of `main` */
  bool bench;    /* with `tests`: the program's `bench` blocks run as the tests (ms_lower_benches) */
  bool unchecked; /* leave out the bounds checks of lists, bytes and strings (ReleaseFast) */
  bool count_ops; /* each block counts its operations (`ms bench --ops`) */
  uint32_t wide_leaves; /* a value of more leaves than this lives in a stack cell; 0 for never */
  bool poison_slots;    /* EmitOptions.poison_slots */
  uint32_t units;       /* 0: auto (Debug: a unit per module); 1: force single-unit; >=2: force per-file CGU split */
  size_t unit_bytes;    /* EmitOptions.unit_bytes */
  MsSpan cranelift;     /* the Cranelift library to write objects with (Debug), empty when LLVM writes them (Release) */
  MsSpan llvm;          /* the shared LLVM library that keys and compiles the CGUs (Release/MinSizeRel) */
  bool llvm_vectorize;  /* ObjectOptions.vectorize */
  MsCache *cache;       /* optional .o cache handle (NULL to bypass) */
  MsSpan output;        /* the executable being built: object files not in the cache go in a scratch directory beside it */
} BackendOptions;

/* A compiled program kept for the fault tables and object generation. */
typedef struct BackendProgram {
  MirModule module;
  MsArena arena;
  MirTableInfo tables;
  MirCguPlan plan;
  BackendUnit *units; /* one per object file to link, in link order; each names its file in `path` */
  uint32_t nunits;
  ObjectScratch scratch;
} BackendProgram;

/* Lowers, optimizes, partitions into units and makes each unit's object file, with Cranelift (Debug) or LLVM, taking
 * unchanged units from the cache. Release `out`, and its scratch object files, with `ms_backend_program_free`. */
bool ms_backend_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options,
                        BackendProgram *out, MsStrBuild *why);
void ms_backend_program_free(BackendProgram *program);

/* Lowers the program from the `main` of module `entry_module`, runs the MIR passes and emits single-unit LLVM IR text
 * for the program, with the C entry point, into `ir`. On failure returns false and `why` says what failed. */
bool ms_backend_ir(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MsStrBuild *ir,
                   MsStrBuild *why);

/* Lowers the program (or its test blocks with `tests`), prepares MIR (or prints raw MIR when `MS_EMIT_RAW` is set),
 * optionally runs the MIR optimizer, and prints the MIR text into `out`. */
bool ms_backend_mir(MsCheckProgram *program, uint32_t entry_module, bool optimize, bool tests, MsStrBuild *out,
                    MsStrBuild *why);

/* Prints the fault sites left unproved after optimization (`ms build --emit faults`), then a count; `only` keeps the
 * functions whose source path contains it. */
bool ms_backend_faults(MsCheckProgram *program, uint32_t entry_module, bool tests, MsSpan only, MsStrBuild *out,
                       MsStrBuild *why);

bool ms_backend_lower_prepared(MsCheckProgram *program, uint32_t entry_module, bool tests, MirModule *module,
                               MsStrBuild *why);
/* Spike: writes the optimized MIR of the functions under `only` as Lean definitions (`ms build --emit lean`). */
bool ms_backend_lean(MsCheckProgram *program, uint32_t entry_module, bool tests, MsSpan only, MsStrBuild *out,
                     MsStrBuild *why);

/* What the unit build (cli/units.c) shares with the rest of the back end. */
/* The passes from lowered MIR to a finished module; `data` is the caller's to free. */
bool ms_backend_passes(MirModule *module, const BackendOptions *options, MirData *data, MsStrBuild *why);
/* A lowering failure is a program error, unless the lowerer labelled it internal. */
void ms_backend_advise_if_internal(MsStrBuild *why);
/* Ends a stage that reported into `detail`: when it failed, `why` gets the detail labelled as a compiler bug. */
bool ms_backend_internal_unless(bool ok, MsStrBuild *detail, MsStrBuild *why);
void ms_backend_units_new(BackendProgram *out, uint32_t count);

#endif
