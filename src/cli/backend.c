/* cli/backend.c: lowering, the MIR passes, the optimiser, CGU partitioning, and emission; cli/units.c builds a Debug
 * program as a unit per module. */
#define _POSIX_C_SOURCE 200809L

#include "cli/backend.h"

#include "base/alloc.h"
#include "base/clock.h"
#include "base/parallel.h"
#include "base/env.h"
#include "cli/cache_keys.h"
#include "cli/units.h"
#include "compiler/emit/emit.h"
#include "compiler/emit_cl/cl_emit.h"
#include "compiler/emit_cl/cranelift_inproc.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir_pipeline.h"
#include "compiler/opt/opt.h"

static bool lower_module(MsCheckProgram *program, uint32_t entry_module, bool tests, bool bench, MirModule *module,
                         MsStrBuild *why) {
  if (tests) {
    return bench ? ms_lower_benches(program, module, why) : ms_lower_tests(program, module, why);
  }
  return ms_lower_program(program, entry_module, module, why);
}

/* The passes from lowered MIR to a finished module; `data` is the caller's to free. */
bool ms_backend_passes(MirModule *module, const BackendOptions *options, MirData *data, MsStrBuild *why) {
  const MirPipelineOptions pipeline = {.verify = options->verify, .verify_final = options->verify_final, .checks = !options->unchecked,
                                       .count_ops = options->count_ops};
  module->inline_leaves = options->cranelift.len != 0;
  return mir_pipeline_prepare(module, &pipeline, why) &&
         (!options->optimize || mir_optimize(module, options->verify, why)) &&
         mir_pipeline_finish(module, &pipeline, data, why);
}

#define INTERNAL_PREFIX "internal compiler error: "

/* Says where to take a compiler bug. */
static void append_report_advice(MsStrBuild *why) {
  ms_strbuild_append_text(why, "\nThis is a bug in ms, not in your program. Please report it at "
                               "https://github.com/manuscript-lang/manuscript/issues with the code that triggers it.\n");
}

/* A lowering failure is a program error, unless the lowerer labelled it internal. */
void ms_backend_advise_if_internal(MsStrBuild *why) {
  size_t at = 0;
  if (ms_span_find(ms_strbuild_span(why), ms_span_of_text(INTERNAL_PREFIX), &at)) {
    append_report_advice(why);
  }
}

/* Ends a stage that reported into `detail`: when it failed, `why` gets the detail labelled as a compiler bug. */
bool ms_backend_internal_unless(bool ok, MsStrBuild *detail, MsStrBuild *why) {
  if (!ok) {
    ms_strbuild_append_text(why, INTERNAL_PREFIX);
    ms_strbuild_append(why, ms_strbuild_span(detail));
    append_report_advice(why);
  }
  ms_strbuild_free(detail);
  return ok;
}

void ms_backend_units_new(BackendProgram *out, uint32_t count) {
  out->units = ms_alloc_zeroed((size_t)count * sizeof *out->units);
  out->nunits = count;
  for (uint32_t u = 0; u < count; u++) {
    out->units[u].ir = ms_strbuild_new();
    out->units[u].object = ms_strbuild_new();
    out->units[u].path = ms_strbuild_new();
  }
}

/* What a planned program's units are keyed and made from. A multi-unit plan has one more unit than CGUs: the
 * `ms_tables` object that names every CGU's table symbol. */
typedef struct PlanBuild {
  const MirModule *module;
  const MirData *data;
  const MirCguPlan *plan;
  const BackendOptions *options;
  ClOptions cl;
  EmitOptions emit;
  MsSpan *table_symbols;
  ObjectCode *codes; /* LLVM: what link_generate leaves for link_finish, by unit */
  bool llvm;
  MsSpan compiler_id;
  MsSpan backend_id;
  MsSpan triple;
  MsSpan module_src;
  uint8_t *purity;
  MsCanonKeyScratch scratch[MS_PARALLEL_MAX_WORKERS];
} PlanBuild;

/* Plans the CGUs and their units. With a cache, resolves what the keys need on this thread. */
static PlanBuild *plan_build_new(MirModule *module, const MirData *data, BackendProgram *kept,
                                 const BackendOptions *options, bool single_unit, bool llvm, const MsCache *cache) {
  mir_cgu_plan_build(module, data, &kept->tables, single_unit, llvm, &kept->plan);
  const uint32_t ncgus = kept->plan.ncgus;
  ms_backend_units_new(kept, ncgus + (kept->plan.multi ? 1u : 0u));
  PlanBuild *b = ms_alloc_zeroed(sizeof *b);
  b->module = module;
  b->data = data;
  b->plan = &kept->plan;
  b->options = options;
  b->llvm = llvm;
  b->table_symbols = ms_alloc((size_t)ncgus * sizeof *b->table_symbols);
  for (uint32_t u = 0; u < ncgus; u++) {
    b->table_symbols[u] = kept->plan.cgus[u].table_symbol;
  }
  if (cache != NULL) {
    b->compiler_id = ms_string_span(&cache->compiler_id);
    b->backend_id = ms_cli_backend_binary_id(!llvm, llvm ? options->llvm : options->cranelift);
    b->triple = emit_host_triple();
  }
  return b;
}

static void plan_build_free(PlanBuild *b) {
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
    ms_cli_canon_scratch_free(&b->scratch[w]);
  }
  ms_free(b->purity);
  ms_free(b->codes);
  ms_free(b->table_symbols);
  ms_free(b);
}

static void plan_key(void *ctx, size_t worker, uint32_t u, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  PlanBuild *b = ctx;
  if (u == b->plan->ncgus) {
    ms_cli_tables_set_key(b->compiler_id, b->backend_id, b->triple, b->llvm ? "llvm" : "cl", b->table_symbols, u,
                          out_key);
  } else if (b->llvm) {
    ms_cli_llvm_mir_cgu_key(b->compiler_id, b->backend_id, b->triple, b->module, b->data, &b->plan->cgus[u],
                            b->plan->multi, &b->emit, b->options->llvm_vectorize, b->purity,
                            b->module_src, &b->scratch[worker], out_key);
  } else {
    ms_cli_cl_cgu_key(b->compiler_id, b->backend_id, b->triple, b->module, b->data, &b->plan->cgus[u],
                      b->plan->multi, &b->cl, &b->scratch[worker], out_key);
  }
}

static bool cl_begin(void *ctx, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  MsStrBuild detail = ms_strbuild_new();
  return ms_backend_internal_unless(cranelift_load(b->options->cranelift, &detail), &detail, why);
}

static bool cl_emit(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  MsStrBuild detail = ms_strbuild_new();
  const bool ok = u == b->plan->ncgus
                      ? clx_emit_tables_set(b->table_symbols, u, &unit->object, &detail)
                      : clx_emit_cgu(b->module, b->data, &b->plan->cgus[u], b->plan->multi, &b->cl, &unit->object,
                                     &detail);
  return ms_backend_internal_unless(ok, &detail, why);
}

/* Cranelift writes the Debug objects; a program it cannot lower is an error, never an LLVM build. */
static bool cranelift_objects(MirModule *module, const MirData *data, BackendProgram *kept,
                              const BackendOptions *options, MsStrBuild *why) {
  MsCache *cache = options->cache != NULL && options->cache->mode != MS_CACHE_OFF ? options->cache : NULL;
  PlanBuild *b = plan_build_new(module, data, kept, options, options->units == 1, false, cache);
  b->cl = (ClOptions){.export_all = true, .places = true, .wide_leaves = options->wide_leaves, .tables = &kept->tables};
  const ObjectBackend backend = {.ctx = b, .key = plan_key, .begin = cl_begin, .steps = {cl_emit}};
  const bool ok = ms_objects_make(&backend, cache, &kept->scratch, kept->units, kept->nunits, why);
  plan_build_free(b);
  return ok;
}

static bool llvm_begin(void *ctx, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  MsStrBuild detail = ms_strbuild_new();
  const bool ok = llvm_load(b->options->llvm, &detail);
  if (!ok) {
    ms_strbuild_append_text(why, "cannot load the LLVM library (MS_LLVM names it): ");
    ms_strbuild_append(why, ms_strbuild_span(&detail));
  }
  ms_strbuild_free(&detail);
  return ok;
}

/* Step one writes each CGU's IR text, labelled as a compiler bug when it fails. */
static bool llvm_ir(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  if (u == b->plan->ncgus) {
    return true;
  }
  MsStrBuild detail = ms_strbuild_new();
  const bool ok = emit_cgu(b->module, b->data, &b->plan->cgus[u], b->plan->multi, &b->emit, &unit->ir, &detail);
  return ms_backend_internal_unless(ok, &detail, why);
}

static ObjectOptions llvm_object_options(const PlanBuild *b, uint32_t u) {
  const MirCgu *cgu = &b->plan->cgus[u];
  return (ObjectOptions){.llvm = b->options->llvm, .speed = true, .vectorize = b->options->llvm_vectorize,
                         .module = b->module, .cgu = cgu, .tables = &cgu->tables};
}

/* Steps two and three are link_generate and link_finish, which emit.h asks to run as two rounds over all CGUs. */
static bool llvm_generate(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  if (u == b->plan->ncgus) {
    return true;
  }
  const ObjectOptions object = llvm_object_options(b, u);
  return link_generate(&object, ms_strbuild_span(&unit->ir), ms_strbuild_span(&unit->path), &b->codes[u], why);
}

static bool llvm_finish(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  if (u == b->plan->ncgus) {
    return true;
  }
  const ObjectOptions object = llvm_object_options(b, u);
  return link_finish(&object, ms_strbuild_span(&unit->path), &b->codes[u], why);
}

/* The `ms_tables` object is assembled in a step of its own, after every CGU: it uses the code generator's Debug
 * settings, which are process-wide, and LLVM crashes generating optimized code once it has been switched to them. */
static bool llvm_tables(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  return u != b->plan->ncgus ||
         link_emit_tables_set(b->options->llvm, b->table_symbols, u, ms_strbuild_span(&unit->path), why);
}

/* LLVM writes the Release objects. A CGU is keyed from its MIR, so a hit skips both its IR text and LLVM. */
static bool llvm_objects(MirModule *module, const MirData *data, BackendProgram *kept, const BackendOptions *options,
                         MsStrBuild *why) {
  const EmitOptions emit = {.places = true, .wide_leaves = options->wide_leaves, .poison_slots = options->poison_slots,
                            .units = options->units, .unit_bytes = options->unit_bytes};
  MsCache *cache = options->cache != NULL && options->cache->mode != MS_CACHE_OFF && options->llvm.len != 0
                       ? options->cache : NULL;
  PlanBuild *b = plan_build_new(module, data, kept, options, !emit_should_split_llvm(module, &emit), true, cache);
  b->emit = emit;
  b->codes = ms_alloc_zeroed((size_t)kept->nunits * sizeof *b->codes);
  if (cache != NULL) {
    b->module_src = kept->plan.multi ? (MsSpan){0} : emit_module_source_name(module);
    b->purity = ms_alloc((module->funcs.len + 1) * sizeof *b->purity);
    emit_compute_purity(module, emit.wide_leaves, b->purity);
  }
  const ObjectBackend backend = {.ctx = b, .key = plan_key, .begin = llvm_begin,
                                 .steps = {llvm_ir, llvm_generate, llvm_finish, llvm_tables},
                                 .writes_files = true};
  const bool ok = ms_objects_make(&backend, cache, &kept->scratch, kept->units, kept->nunits, why);
  for (uint32_t u = 0; u < kept->nunits; u++) {
    link_discard(&b->codes[u]);
  }
  plan_build_free(b);
  return ok;
}

/* Names the symbols; with `kept`, the fault tables are wanted, and the table info is read before the functions are
 * renamed. Without it, emits the whole program as one unit of LLVM IR text. */
static bool name_or_emit(MirModule *module, MirData *data, BackendProgram *kept, const BackendOptions *options,
                         MsStrBuild *single_ir, MsStrBuild *why) {
  if (kept != NULL) {
    mir_table_info(&kept->arena, module, &kept->tables);
  }
  mir_name_symbols(module);
  mir_data_name_symbols(module, data);
  if (kept != NULL) {
    return true;
  }
  const EmitOptions emit = {.places = false, .wide_leaves = options->wide_leaves,
                            .poison_slots = options->poison_slots, .units = 1, .unit_bytes = 0};
  if (!emit_module(module, data, &emit, single_ir, why)) {
    return false;
  }
  emit_entry_main(module, false, single_ir);
  return true;
}

static bool compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MirModule *module,
                    BackendProgram *kept, MsStrBuild *single_ir, MsStrBuild *why) {
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  MirData data = {0};
  bool ok = lower_module(program, entry_module, options->tests, options->bench, module, why);
  ms_build_time_step(report, "  lower", &mark);
  if (!ok) {
    ms_backend_advise_if_internal(why);
  } else {
    /* A failure after lowering is a compiler bug. */
    MsStrBuild detail = ms_strbuild_new();
    ok = ms_backend_passes(module, options, &data, &detail);
    ms_build_time_step(report, "  opt", &mark);
    ok = ms_backend_internal_unless(ok && name_or_emit(module, &data, kept, options, single_ir, &detail), &detail, why);
  }
  if (ok && kept != NULL) {
    ok = options->cranelift.len != 0 ? cranelift_objects(module, &data, kept, options, why)
                                     : llvm_objects(module, &data, kept, options, why);
  }
  if (ok) {
    ms_build_time_step(report, "  emit", &mark);
  }
  mir_data_free(&data);
  return ok;
}

bool ms_backend_mir(MsCheckProgram *program, uint32_t entry_module, bool optimize, bool tests, MsStrBuild *out,
                    MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  bool ok = lower_module(program, entry_module, tests, false, &module, why);
  MsString raw = ms_string_empty();
  if (ok && ms_env_get("MS_EMIT_RAW", &raw) && ms_string_span(&raw).len != 0) {
    mir_print_module(&module, out); /* what lowering made, before elaboration: its scope markers and unwind exits */
    ms_string_release(&raw);
    mir_module_free(&module);
    return true;
  }
  ms_string_release(&raw);
  const MirPipelineOptions pipeline = {.verify = true, .checks = true};
  ok = ok && mir_pipeline_prepare(&module, &pipeline, why);
  ok = ok && (!optimize || mir_optimize(&module, true, why));
  if (ok) {
    mir_print_module(&module, out);
  }
  mir_module_free(&module);
  return ok;
}

/* Lowers the program and runs the preparation passes (the form `--emit mir` prints before optimizing). */
bool ms_backend_lower_prepared(MsCheckProgram *program, uint32_t entry_module, bool tests, MirModule *module,
                               MsStrBuild *why) {
  const MirPipelineOptions pipeline = {.verify = true, .checks = true};
  return lower_module(program, entry_module, tests, false, module, why) && mir_pipeline_prepare(module, &pipeline, why);
}

/* A division whose divisor is a constant other than 0 (and -1 for signed) cannot fault; the back end folds the check. */
static bool divisor_constant_safe(const MirFunc *func, const MirInst *inst) {
  if (inst->op != MOP_UDivChk && inst->op != MOP_URemChk && inst->op != MOP_SDivChk && inst->op != MOP_SRemChk) {
    return false;
  }
  const bool is_signed = inst->op == MOP_SDivChk || inst->op == MOP_SRemChk;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *def = &insts->ptr[i];
      if (inst->nargs < 2 || def->res != inst->args[1] || def->op != MOP_IConst || def->imm.tag != MI_INT) continue;
      return def->imm.i != 0 && (!is_signed || def->imm.i != -1);
    }
  }
  return false;
}

/* Prints one site as `file:line: function: what not proved`, by the site's own file (a body may come from another file).
 * False when the site has no source line or its file is not under `only`. */
static bool fault_site_line(const MirModule *module, MirLoc loc, MsSpan fname, const char *what, MsSpan only,
                            MsStrBuild *out) {
  if (mir_loc_none(loc) || loc.file >= module->files.len) return false;
  const MsSpan file = module->files.ptr[loc.file];
  size_t at = 0;
  if (only.len != 0 && !ms_span_find(file, only, &at)) return false;
  ms_strbuild_printf(out, "%.*s:%u: %.*s: %s%s\n", (int)file.len, file.ptr, loc.line, (int)fname.len, fname.ptr, what,
                     what[0] == 'f' ? "" : " not proved");
  return true;
}

/* The fault sites the optimizer could not prove unreachable: a checked operation (overflow, division, index, narrowing)
 * left in an optimized function, or a path that ends in a fault. A function with none cannot fault for any input. */
bool ms_backend_faults(MsCheckProgram *program, uint32_t entry_module, bool tests, MsSpan only, MsStrBuild *out,
                       MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  bool ok = lower_module(program, entry_module, tests, false, &module, why);
  const MirPipelineOptions pipeline = {.verify = true, .checks = true};
  ok = ok && mir_pipeline_prepare(&module, &pipeline, why) && mir_optimize(&module, true, why);
  uint32_t unproved = 0, clean = 0;
  for (size_t f = 0; ok && f < module.funcs.len; f++) {
    const MirFunc *func = &module.funcs.ptr[f];
    if (func->glue) continue;
    const MsSpan fname = ms_names_span(&module.names, func->name);
    uint32_t sites = 0;
    for (size_t b = 0; b < func->blocks.len; b++) {
      const MirBlockData *block = &func->blocks.ptr[b];
      for (size_t i = 0; i < block->insts.len; i++) {
        const MirInst *inst = &block->insts.ptr[i];
        if (!mir_op_has_fault_site(inst->op) || divisor_constant_safe(func, inst)) continue;
        sites += fault_site_line(&module, inst->loc, fname, mir_op_info[inst->op].name, only, out) ? 1u : 0u;
      }
      if (block->term.kind == MT_FAULT) sites += fault_site_line(&module, block->term_loc, fname, "fault reachable", only, out) ? 1u : 0u;
    }
    unproved += sites;
    size_t at = 0;
    const bool in_scope = only.len == 0 || (func->loc.file < module.files.len &&
                                            ms_span_find(module.files.ptr[func->loc.file], only, &at));
    clean += sites == 0 && in_scope ? 1 : 0;
  }
  if (ok) ms_strbuild_printf(out, "%u unproved fault sites; %u functions with none\n", unproved, clean);
  mir_module_free(&module);
  return ok;
}

bool ms_backend_ir(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MsStrBuild *ir,
                   MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  BackendOptions one = *options;
  one.units = 1;
  const bool ok = compile(program, entry_module, &one, &module, NULL, ir, why);
  mir_module_free(&module);
  return ok;
}

bool ms_backend_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options,
                        BackendProgram *out, MsStrBuild *why) {
  *out = (BackendProgram){.arena = ms_arena_new(), .scratch = {.output = options->output, .dir = ms_string_empty()}};
  mir_module_init(&out->module);
  if (options->cranelift.len != 0 && options->units != 1 && !options->tests && !options->bench) {
    return ms_units_compile(program, entry_module, options, out, why);
  }
  return compile(program, entry_module, options, &out->module, out, NULL, why);
}

void ms_backend_program_free(BackendProgram *program) {
  for (uint32_t u = 0; u < program->nunits; u++) {
    ms_strbuild_free(&program->units[u].ir);
    ms_strbuild_free(&program->units[u].object);
    ms_strbuild_free(&program->units[u].path);
  }
  ms_free(program->units);
  program->units = NULL;
  program->nunits = 0;
  if (program->plan.cgus != NULL) {
    mir_cgu_plan_free(&program->plan);
  }
  mir_module_free(&program->module);
  ms_arena_free(&program->arena);
  ms_objects_scratch_free(&program->scratch);
}
