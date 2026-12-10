/* compiler/lower/lower.h: lowering, the entry point of the lower layer.
 *
 * Turns a checked program into one MirModule. The program's functions are lowered on demand from its entry
 * function: each reached function, with each distinct set of type arguments, becomes one MIR function
 * (generics are instantiated here, so MIR holds no type variable). The checker's facts (compiler/check/
 * facts.h) say what every name, call, conversion, constant and use means; the syntax tree says the shape. */
#ifndef MS_COMPILER_LOWER_LOWER_H
#define MS_COMPILER_LOWER_LOWER_H

#include "base/list.h"
#include "base/strbuild.h"
#include "compiler/check/program.h"
#include "compiler/mir/mir.h"

/* Lowers the program whose entry module is `entry_module` (the module declaring `main`). `module` must be
 * initialised with mir_module_init and is filled in. On failure `error` holds the reason and the module is
 * unusable. */
bool ms_lower_program(MsCheckProgram *program, uint32_t entry_module, MirModule *module, MsStrBuild *error);

/* A function or method another unit must define: the declaring module, the declaration's node, and the `ML_IMPORT`
 * function that stands for it in the unit that calls it. */
typedef struct MsLowerNeed {
  uint32_t module, node, func;
} MsLowerNeed;

MS_LIST_DEFINE(MsLowerNeedList, ms_lower_need_list, MsLowerNeed)

/* A function or method a module's unit can define, under the name the linker knows it by in every unit. */
typedef struct MsLowerExport {
  MsSpan name;
  uint32_t node;
} MsLowerExport;

MS_LIST_DEFINE(MsLowerExportList, ms_lower_export_list, MsLowerExport)

/* Appends every unit function of `module`, ascending by name; the names are copied into `arena`. */
void ms_lower_unit_exports(MsCheckProgram *program, uint32_t module, MsArena *arena, MsLowerExportList *out);

/* Lowers one module as a unit of its own into `module`: of its functions and methods that take no type argument,
 * those whose nodes are in `wanted` (ascending), and `main` when `is_entry`, are lowered and marked `ML_EXPORT`. A
 * call to such a function of another module becomes an `ML_IMPORT` stub and one entry of `needs`: that module's unit
 * must be lowered with it wanted. Generic instances, closures and glue are lowered `ML_INTERNAL` where they are used. */
bool ms_lower_unit(MsCheckProgram *program, uint32_t only_module, bool is_entry, const uint32_t *wanted, size_t nwanted,
                   MirModule *module, MsLowerNeedList *needs, MsStrBuild *error);

/* One 32-byte hash per module of the graph (`program->user_modules`): the generic bodies and borrowed-result
 * summaries of everything it can reach, which its unit's object depends on beyond its own source. */
void ms_lower_unit_dep_hashes(MsCheckProgram *program, uint8_t (*out_hashes)[32]);

/* Lowers the program's tests under a test entry instead of `main`: one runner per test file of the program's own
 * modules (not the bundled standard library, no `bench` blocks), in module order, handed to `run_test_files` of
 * src/stdlib/internal/test/runner.ms. A test's index is its position among the tests in module order and then
 * declaration order. Needs the runner module in `program`. */
bool ms_lower_tests(MsCheckProgram *program, MirModule *module, MsStrBuild *error);

/* The same for the program's `bench` blocks: each runs as a test whose body is `run_bench_block(body, operations)`
 * of src/stdlib/test/bench.ms, which repeats and times it. Needs the runner and the bench driver modules in `program`. */
bool ms_lower_benches(MsCheckProgram *program, MirModule *module, MsStrBuild *error);

#endif
