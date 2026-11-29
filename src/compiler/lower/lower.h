/* compiler/lower/lower.h: lowering, the entry point of the lower layer.
 *
 * Turns a checked program into one MirModule. The program's functions are lowered on demand from its entry
 * function: each reached function, with each distinct set of type arguments, becomes one MIR function
 * (generics are instantiated here, so MIR holds no type variable). The checker's facts (compiler/check/
 * facts.h) say what every name, call, conversion, constant and use means; the syntax tree says the shape. */
#ifndef MS_COMPILER_LOWER_LOWER_H
#define MS_COMPILER_LOWER_LOWER_H

#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/mir/mir.h"

/* Lowers the program whose entry module is `entry_module` (the module declaring `main`). `module` must be
 * initialised with mir_module_init and is filled in. On failure `error` holds the reason and the module is
 * unusable. */
bool ms_lower_program(MsCheckProgram *program, uint32_t entry_module, MirModule *module, MsStrBuild *error);

/* Lowers the program's tests under a test entry instead of `main`: one runner per test file of the program's own
 * modules (not the bundled standard library, no `bench` blocks), in module order, handed to `run_test_files` of
 * src/stdlib/internal/test_runner.ms. A test's index is its position among the tests in module order and then
 * declaration order. Needs the runner module in `program`. */
bool ms_lower_tests(MsCheckProgram *program, MirModule *module, MsStrBuild *error);

/* The same for the program's `bench` blocks: each runs as a test whose body is `run_bench_block(body, operations)`
 * of src/stdlib/test/bench.ms, which repeats and times it. Needs the runner and the bench driver modules in `program`. */
bool ms_lower_benches(MsCheckProgram *program, MirModule *module, MsStrBuild *error);

typedef enum MsLowerVerifyIntrinsic {
  MS_LVINT_NONE = 0,
  MS_LVINT_GIVEN,
  MS_LVINT_REQUIRE,
  MS_LVINT_PROVE
} MsLowerVerifyIntrinsic;

typedef struct MsVerifyBlockMir {
  uint32_t func_id;
  uint32_t module_index;
  MsSpan name;
  MsPos pos;
} MsVerifyBlockMir;

typedef struct MsVerifyTypeMir {
  MirTy mir_ty;
  uint32_t module_index;
  MsSpan type_name;
  uint32_t inv_fn;
  uint32_t trans_fn;
  MsPos inv_pos;
  MsPos trans_pos;
} MsVerifyTypeMir;

typedef struct MsVerifyMutMethodMir {
  uint32_t func_id;
  uint32_t type_idx;
  uint32_t module_index;
  MsSpan name;
  MsPos pos;
} MsVerifyMutMethodMir;

typedef struct MsVerifyLowered {
  MsVerifyBlockMir *blocks;
  uint32_t nblocks;
  MsVerifyTypeMir *types;
  uint32_t ntypes;
  MsVerifyMutMethodMir *mut_methods;
  uint32_t nmut_methods;
  MsVerifyMutMethodMir *builders; /* functions that build a law-bearing value; type_idx is unused */
  uint32_t nbuilders;
  uint8_t *intrinsics; /* indexed by MirFunc id (length nintrinsics): MsVerifyIntrinsic */
  uint32_t nintrinsics;
} MsVerifyLowered;

/* Lowers all user `verify` blocks, `invariant()` / `transition(next)` methods, `fn var T.*` methods on verified types,
 * and the `builders` (functions and methods that build a law-bearing value) into `module` (Raw MIR, without drop
 * elaboration), populating `out` in `module->arena`. A generic builder is left out and reported in `out`. */
bool ms_lower_verify(MsCheckProgram *program, MirModule *module, const MsNodeRef *builders, uint32_t nbuilders,
                     MsVerifyLowered *out, MsStrBuild *error);

#endif
