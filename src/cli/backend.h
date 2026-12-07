/* cli/backend.h: the back end as one call: a checked program in, per-file CGUs (LLVM IR or Cranelift objects) out. */
#ifndef MS_CLI_BACKEND_H
#define MS_CLI_BACKEND_H

#include "base/cache.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/emit/object.h"
#include "compiler/mir/mir_cgu.h"
#include "compiler/mir/mir_tables.h"

typedef struct BackendOptions {
  bool optimize; /* run the MIR optimiser; only `ms build --emit mir` leaves it off, to show the MIR before it */
  bool compact;  /* the MIR optimiser inlines only small callees (Debug: a smaller module compiles faster) */
  bool verify;   /* verify the module after every pass of the pipeline */
  bool verify_final; /* verify it once, when the passes are done (cheaper than `verify`) */
  bool tests;    /* start at the test entry (ms_lower_tests) instead of `main` */
  bool bench;    /* with `tests`: the program's `bench` blocks run as the tests (ms_lower_benches) */
  bool count_ops; /* each block counts its operations (`ms bench --ops`) */
  uint32_t wide_leaves; /* a value of more leaves than this lives in a stack cell; 0 for never */
  bool wide_hide;       /* keep those cells out of LLVM's reach (volatile leaf loads): Debug frames, not optimization */
  bool poison_slots;    /* EmitOptions.poison_slots */
  uint32_t units;       /* 0: auto-split; 1: force single-unit; >=2: force per-file CGU split */
  size_t unit_bytes;    /* EmitOptions.unit_bytes */
  MsSpan llvm;          /* the LLVM library that compiles the units (Release): part of the key of a unit keyed from its MIR */
  bool debug;           /* a Debug build: the LLVM objects use -O2 and no vectorizers */
  MsSpan cranelift;     /* the Cranelift library to write objects with (Debug), empty when LLVM writes them (Release) */
  MsCache *cache;       /* optional .o cache handle for native Debug builds (NULL to bypass) */
} BackendOptions;

/* One compiled CGU (or the synthetic `tables_set.o` when `native && plan.multi`). */
typedef struct BackendUnit {
  MsStrBuild ir;          /* LLVM IR text when `!native` */
  MsStrBuild object;      /* raw object bytes when `native` and not stored/hit in cache */
  MsString cached_object; /* path of cached object on disk when `native` hit or stored it */
  uint8_t cache_key[MS_CACHE_KEY_LEN];
  bool has_key;
  bool cache_hit;
  bool cache_stored;
} BackendUnit;

/* The options the LLVM library compiles one unit with: the back end keys a unit from them and the pipeline compiles it
 * with them, so they are written once. `module` is the renamed module the fault tables read. */
static inline ObjectOptions ms_backend_object_options(const BackendOptions *options, const MirModule *module,
                                                      const MirCgu *cgu) {
  return (ObjectOptions){.llvm = options->llvm, .speed = true, .debug = options->debug, .vectorize = !options->debug,
                         .module = module, .cgu = cgu, .tables = &cgu->tables};
}

/* A compiled program kept for the fault tables and object generation. */
typedef struct BackendProgram {
  MirModule module;
  MsArena arena;
  MirTableInfo tables;
  MirCguPlan plan;
  BackendUnit *units; /* length `nunits` (`plan.ncgus`, plus 1 for `tables_set.o` when `native && plan.multi`) */
  uint32_t nunits;
  bool native;
} BackendProgram;

/* Lowers, optimizes, partitions into per-file CGUs, and emits either Cranelift Debug objects (with caching)
 * or per-CGU LLVM IR text into `out`. Release `out` with `ms_backend_program_free`. */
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

#endif
