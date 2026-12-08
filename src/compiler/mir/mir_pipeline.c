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

bool mir_pipeline_prepare(MirModule *module, const MirPipelineOptions *options, MsStrBuild *error) {
  module->drops_cached = true;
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
