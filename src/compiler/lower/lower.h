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

/* Computes a bitset (length `program->symbols.len`) of top-level functions referenced anywhere in the program
 * (plus `main` in `entry_module`) so `ms_lower_file` skips unreached top-level functions. Caller frees with `ms_free`. */
uint8_t *ms_lower_referenced_fns(MsCheckProgram *program, uint32_t entry_module);

/* Lowers one user module `only_module` independently into `module`: reached non-generic user functions/methods in
 * `only_module` are lowered and marked `ML_EXPORT`; calls to non-generic user functions/methods in other user
 * modules become `ML_IMPORT` declaration stubs; generics, stdlib, and glue are lowered `ML_INTERNAL` on demand. */
bool ms_lower_file(MsCheckProgram *program, uint32_t only_module, bool is_entry, const uint8_t *referenced_fns,
                   MirModule *module, MsStrBuild *error);

/* Computes one 32-byte hash per user module capturing transitive dependencies' generic function/method bodies,
 * non-generic `ret_borrowed` summaries, and this module's referenced top-level function set for cache-before-lower keys. */
void ms_lower_file_dep_hashes(MsCheckProgram *program, const uint8_t *referenced_fns, uint8_t (*out_hashes)[32]);

/* Lowers the program's tests under a test entry instead of `main`: one runner per test file of the program's own
 * modules (not the bundled standard library, no `bench` blocks), in module order, handed to `run_test_files` of
 * src/stdlib/internal/test_runner.ms. A test's index is its position among the tests in module order and then
 * declaration order. Needs the runner module in `program`. */
bool ms_lower_tests(MsCheckProgram *program, MirModule *module, MsStrBuild *error);

/* The same for the program's `bench` blocks: each runs as a test whose body is `run_bench_block(body, operations)`
 * of src/stdlib/test/bench.ms, which repeats and times it. Needs the runner and the bench driver modules in `program`. */
bool ms_lower_benches(MsCheckProgram *program, MirModule *module, MsStrBuild *error);

#endif
