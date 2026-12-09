/* compiler/mir/mir_array_ret.c: a function that returns an array writes it into storage the caller made. */
#include "compiler/mir/mir_internal.h"

static MirValue mir_array_emit(MirFunc *func, MirInstList *out, MirOp op, const MirValue *args, uint32_t count,
                               MirImm imm, MirTy ty, MirLoc loc, MirModule *module) {
  const MirValue res = ty == MIR_NONE ? MIR_NONE : mir_new_value(func, ty);
  mir_inst_list_push(out, mir_inst(op, imm, res, loc, mir_args_copy(module, args, count), count));
  return res;
}

static uint32_t array_bytes(MirLayouts *layouts, MirTy array) {
  const MirTyData *data = mir_ty_data(layouts->module, array);
  return mir_type_mem(layouts, data->elem).size * data->id;
}

/* `fn f(..) Array[T, N]` becomes `fn f(ret ptr, ..) Void`: `ret v` copies the bits of `v` into `ret` and forgets `v`
 * (a move), and each call passes a fresh Slot that becomes the call's result. A function whose address is taken (a
 * closure, a method in a vtable) keeps the array result; the verifier reports it. A function another unit calls is
 * rewritten whatever its own unit does with it, and so is its declaration in the units that import it: the two sides
 * must agree from the signature alone. */
void mir_array_results(MirModule *module) {
  const size_t nfuncs = module->funcs.len;
  bool *rewrite = MS_ARENA_NEW_ARRAY(&module->arena, bool, nfuncs + 1);
  bool any = false;
  for (size_t i = 0; i < nfuncs; i++) {
    const MirFunc *f = &module->funcs.ptr[i];
    rewrite[i] = f->kind == MFK_NORMAL && (f->linkage != ML_INTERNAL || f->blocks.len != 0) && mir_ty_data(module, f->ret)->kind == MK_ARRAY;
    any = any || rewrite[i];
  }
  if (!any) return;
  for (size_t i = 0; i < nfuncs; i++) {
    const MirFunc *f = &module->funcs.ptr[i];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      for (size_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
        if (inst->imm.tag == MI_FUNC && inst->op != MOP_Call && inst->imm.a < nfuncs && module->funcs.ptr[inst->imm.a].linkage == ML_INTERNAL) rewrite[inst->imm.a] = false;
      }
    }
  }
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  MirTy *arrays = MS_ARENA_NEW_ARRAY(&module->arena, MirTy, nfuncs + 1);
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i];
    if (!rewrite[i]) continue;
    arrays[i] = f->ret;
    MirParam *params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, (size_t)f->nparams + 1);
    params[0] = (MirParam){arrays[i], (uint8_t)MM_BORROW};
    for (uint32_t p = 0; p < f->nparams; p++) params[p + 1] = f->params[p];
    f->params = params;
    f->nparams++;
    f->ret = MIR_VOID;
    if (f->blocks.len == 0) continue; /* an import: its signature is all there is */
    MirBlockParamList entry = {0};
    const MirValue ret_ptr = mir_new_value(f, arrays[i]);
    mir_block_param_list_push(&entry, (MirBlockParam){ret_ptr, (uint8_t)MM_BORROW});
    for (size_t p = 0; p < f->blocks.ptr[0].params.len; p++) mir_block_param_list_push(&entry, f->blocks.ptr[0].params.ptr[p]);
    f->blocks.ptr[0].params = entry;
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *block = &f->blocks.ptr[bi];
      if (block->term.kind != MT_RET || block->term.value == MIR_NONE) continue;
      const MirValue value = block->term.value;
      const MirValue size = mir_array_emit(f, &block->insts, MOP_IConst, NULL, 0, mir_imm_int(array_bytes(&layouts, arrays[i])), MIR_INT, block->term_loc, module);
      const MirValue copy[3] = {ret_ptr, value, size};
      (void)mir_array_emit(f, &block->insts, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE, block->term_loc, module);
      (void)mir_array_emit(f, &block->insts, MOP_Forget, &value, 1, mir_imm_none(), MIR_NONE, block->term_loc, module);
      block->term.value = MIR_NONE;
    }
  }
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirInstList out = {0};
      bool changed = false;
      for (size_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        MirInst inst = f->blocks.ptr[bi].insts.ptr[ii];
        if (inst.op != MOP_Call || inst.imm.tag != MI_FUNC || inst.imm.a >= nfuncs || !rewrite[inst.imm.a] || inst.res == MIR_NONE) {
          mir_inst_list_push(&out, inst);
          continue;
        }
        const MirTy array = arrays[inst.imm.a];
        mir_inst_list_push(&out, mir_inst(MOP_Slot, mir_imm_int(array_bytes(&layouts, array)), inst.res, inst.loc, mir_args_copy(module, NULL, 0), 0));
        MirValue *args = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, (size_t)inst.nargs + 1);
        args[0] = inst.res;
        for (uint32_t a = 0; a < inst.nargs; a++) args[a + 1] = inst.args[a];
        mir_inst_list_push(&out, mir_inst(MOP_Call, inst.imm, mir_new_value(f, MIR_VOID), inst.loc, args, inst.nargs + 1));
        changed = true;
      }
      if (changed) mir_block_set_insts(&f->blocks.ptr[bi], &out);
      else mir_inst_list_free(&out);
    }
  }
  mir_layouts_free(&layouts);
}
