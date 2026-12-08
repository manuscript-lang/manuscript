/* compiler/mir/mir_pipeline.c: see mir_pipeline.h. */
#include "compiler/mir/mir_pipeline.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_depth.h"
#include "compiler/mir/mir_desc.h"
#include "compiler/mir/mir_elab.h"
#include "compiler/mir/mir_expand.h"
#include "compiler/mir/mir_lower_ops.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/mir/mir_verify.h"

/* Prepends `msrt_ops_add(n)` to every block, where `n` counts instructions plus terminator. */
static void count_ops(MirModule *module) {
  const MirTy int_param = MIR_INT;
  const uint32_t add = mir_extern_get(module, ms_span_of_text("msrt_ops_add"), &int_param, 1, MIR_VOID, true, MR_NONE);
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    MirFunc *func = &module->funcs.ptr[index];
    for (uint32_t block = 0; block < func->blocks.len; block++) {
      MirBlockData *data = &func->blocks.ptr[block];
      const MirLoc loc = data->insts.len > 0 ? data->insts.ptr[0].loc : data->term_loc;
      const MirValue count = mir_new_value(func, MIR_INT);
      const MirValue done = mir_new_value(func, MIR_VOID);
      MirInst head[2] = {
          mir_inst(MOP_IConst, mir_imm_int((int64_t)data->insts.len + 1), count, loc, mir_args_copy(module, NULL, 0), 0),
          mir_inst(MOP_CallRt, mir_imm_ext(add), done, loc, mir_args_copy(module, &count, 1), 1),
      };
      const uint32_t at = block == 0 ? mir_entry_insert_at(func) : 0;
      mir_block_insert(data, at, &head[1]);
      mir_block_insert(data, at, &head[0]);
    }
  }
}

static bool verified(const MirModule *module, const char *pass, MsStrBuild *error) {
  MirVerifyErrors errors = {0};
  const bool ok = mir_verify_module(module, false, &errors);
  if (!ok) {
    ms_strbuild_printf(error, "module does not verify after %s:", pass);
    for (size_t index = 0; index < errors.errors.len; index++) {
      ms_strbuild_append_byte(error, '\n');
      mir_verify_error_text(&errors.errors.ptr[index], error);
    }
  }
  mir_verify_errors_free(&errors);
  return ok;
}

/* Marks functions whose return value comes from a `@borrows` / `mir_result_views` instruction so `opt_lastuse`
 * preserves caller arguments even when the wrapper is not inlined. */
static void mark_ret_views(MirModule *module) {
  bool changed = false;
  do {
    changed = false;
    for (size_t fi = 0; fi < module->funcs.len; fi++) {
      MirFunc *f = &module->funcs.ptr[fi];
      if (f->ret_view || f->blocks.len == 0) continue;
      for (size_t bi = 0; bi < f->blocks.len && !f->ret_view; bi++) {
        const MirBlockData *blk = &f->blocks.ptr[bi];
        if (blk->term.kind != MT_RET || blk->term.value == MIR_NONE) continue;
        const MirValue rv = blk->term.value;
        for (size_t b2 = 0; b2 < f->blocks.len && !f->ret_view; b2++) {
          const MirBlockData *d = &f->blocks.ptr[b2];
          for (size_t ii = 0; ii < d->insts.len; ii++) {
            if (d->insts.ptr[ii].res == rv) {
              if (mir_result_views(module, f, &d->insts.ptr[ii])) {
                f->ret_view = true;
                changed = true;
              }
              break;
            }
          }
        }
      }
    }
  } while (changed);
}

bool mir_pipeline_prepare(MirModule *module, const MirPipelineOptions *options, MsStrBuild *error) {
  module->drops_cached = true;
  mark_ret_views(module);
  (void)mir_depth_mark(module);
  return mir_elaborate(module, error) && (!options->verify || verified(module, "elaborate", error));
}

bool mir_pipeline_finish(MirModule *module, const MirPipelineOptions *options, MirGlue *glue, MsStrBuild *error) {
  if (options->count_ops) {
    count_ops(module);
  }
  (void)mir_expand(module, options->checks);
  if ((options->verify || options->verify_final) && !verified(module, "expand", error)) {
    return false;
  }
  mir_desc_glue(module);
  mir_glue_run_and_expand(module, glue);
  (void)mir_depth_lower(module);
  return true;
}

void mir_pipeline_backend(MirModule *module, const MirGlue *glue, MirData *data) {
  mir_lower_ops(module, glue);
  mir_data_build(module, glue, data);
}
