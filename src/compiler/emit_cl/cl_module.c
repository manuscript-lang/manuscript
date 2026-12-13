/* Owns the Cranelift module driver, static data, fault tables, records, and unchecked lists. */
#include "compiler/emit_cl/cl_emit.h"
#include "compiler/emit_cl/cl_cx.h"
#include "abi/layout.h"
#include "base/alloc.h"
#include <stdio.h>
#include <stdlib.h>
#include "base/fatal.h"

static const char *clx_c_name(MsStrBuild *text, MsSpan name) {
  ms_strbuild_clear(text); ms_strbuild_append(text, name); ms_strbuild_append_byte(text, '\0');
  return (const char *)ms_strbuild_span(text).ptr;
}
static void add_param(cl *cl, cl_sig sig, cl_type type) { cl_sig_param(cl, sig, type, type == CL_I8 ? CL_EXT_U : CL_EXT_NONE); }

static cl_sig function_sig(ClCx *cx, const MirFunc *func) {
  cl *cl = cx->mod->cl; cl_sig sig = cl_sig_new(cl); MsSpan result = clx_leaves(cx, func->ret);
  if (result.len > 1) add_param(cl, sig, CL_I64);
  for (uint32_t p = 0; p < func->nparams; p++) {
    if (clx_is_indirect(cx, func->params[p].ty)) { add_param(cl, sig, CL_I64); continue; }
    MsSpan leaves = clx_leaves(cx, func->params[p].ty);
    for (uint32_t l = 0; l < leaves.len; l++) add_param(cl, sig, clx_reg_type(leaves.ptr[l]));
  }
  if (result.len == 1) { const cl_type t = clx_reg_type(result.ptr[0]); cl_sig_ret(cl, sig, t, t == CL_I8 ? CL_EXT_U : CL_EXT_NONE); }
  return sig;
}

cl_sig clx_extern_signature(ClCx *cx, const MirExtern *def) {
  cl *cl = cx->mod->cl; cl_sig c_sig;
  if (clx_c_sig(cx, def, &c_sig)) return c_sig;
  const bool is_c = mir_extern_is_c(cx->module, def); cl_sig sig = cl_sig_new(cl);
  const uint32_t declared = def->variadic ? def->nfixed : def->nparams;
  for (uint32_t p = def->indirect ? 1 : 0; p < declared; p++) {
    const MirTy type = def->params[p].ty;
    if (type == MIR_PTR || !mir_rt_direct(cx->module, cx->layouts, type)) { add_param(cl, sig, CL_I64); continue; }
    MsSpan leaves = clx_leaves(cx, type);
    if (def->c_abi && leaves.len == 1) { clx_c_scalar_param(cl, sig, leaves.ptr[0]); continue; }
    for (uint32_t l = 0; l < leaves.len; l++) add_param(cl, sig, leaves.ptr[l] == MIR_LEAF_F32 && is_c ? CL_F32 : clx_reg_type(leaves.ptr[l]));
  }
  MsSpan result = clx_leaves(cx, def->ret);
  const bool direct = mir_rt_direct(cx->module, cx->layouts, def->ret), option = mir_rt_scalar_option(cx->layouts, def->ret);
  if (!direct || option) add_param(cl, sig, CL_I64);
  if (option) cl_sig_ret(cl, sig, CL_I8, CL_EXT_U);
  else if (direct && result.len == 1) { const cl_type t = clx_rt_leaf_type(result.ptr[0], is_c); cl_sig_ret(cl, sig, t, !def->c_abi && t == CL_I8 ? CL_EXT_U : CL_EXT_NONE); }
  return sig;
}

static ClCx scratch_cx(ClModule *mod) { return (ClCx){.mod = mod, .module = mod->module, .layouts = mod->layouts}; }

cl_func clx_extern_func(ClModule *mod, uint32_t external) {
  if (mod->extern_made[external]) return mod->externs[external];
  const MirModule *module = mod->module; const uint32_t limit = mod->multi ? mod->cgu->nref_externs : external;
  for (uint32_t i = 0; i < limit; i++) {
    const uint32_t cand = mod->multi ? mod->cgu->ref_externs[i] : i;
    if (mod->multi && cand == external) break;
    if (module->externs.ptr[cand].name == module->externs.ptr[external].name) { mod->externs[external] = clx_extern_func(mod, cand); mod->extern_made[external] = true; return mod->externs[external]; }
  }
  ClCx cx = scratch_cx(mod); const MirExtern *def = &module->externs.ptr[external]; MsStrBuild text = ms_strbuild_new();
  mod->externs[external] = cl_declare_func(mod->cl, clx_c_name(&text, ms_names_span(&module->names, def->name)), clx_extern_signature(&cx, def), CL_IMPORT);
  mod->extern_made[external] = true; ms_strbuild_free(&text); return mod->externs[external];
}

static void cache_named(ClModule *mod, const char *name, cl_func func) {
  if (mod->nnamed == mod->cap_named) { mod->cap_named = mod->cap_named == 0 ? 32 : mod->cap_named * 2; mod->named = ms_realloc(mod->named, mod->cap_named * sizeof *mod->named); }
  mod->named[mod->nnamed++] = (struct ClNamed){name, func};
}

cl_func clx_runtime_func(ClModule *mod, const char *name, uint32_t nargs, bool has_result) {
  for (uint32_t i = 0; i < mod->nnamed; i++) if (mod->named[i].name == name) return mod->named[i].func;
  const MirModule *module = mod->module; const MsSpan wanted = ms_span_of_text(name);
  const uint32_t n = mod->multi ? mod->cgu->nref_externs : (uint32_t)module->externs.len;
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t idx = mod->multi ? mod->cgu->ref_externs[i] : i;
    if (ms_span_equal(ms_names_span(&module->names, module->externs.ptr[idx].name), wanted)) { const cl_func f = clx_extern_func(mod, idx); cache_named(mod, name, f); return f; }
  }
  cl_sig sig = cl_sig_new(mod->cl);
  for (uint32_t arg = 0; arg < nargs; arg++) cl_sig_param(mod->cl, sig, CL_I64, CL_EXT_NONE);
  if (has_result) cl_sig_ret(mod->cl, sig, CL_I64, CL_EXT_NONE);
  const cl_func func = cl_declare_func(mod->cl, name, sig, CL_IMPORT); cache_named(mod, name, func); return func;
}

cl_func clx_post_func(ClModule *mod, ClPost post) {
  static const struct { const char *name; uint32_t nargs; } POSTS[CLX_POST_COUNT] = {
      [CLX_POST_INT_OVERFLOW] = {"msrt_post_int_overflow", 0}, [CLX_POST_INT_RANGE] = {"msrt_post_int_range", 0},
      [CLX_POST_DIV_ZERO] = {"msrt_post_div_zero", 0},         [CLX_POST_REM_ZERO] = {"msrt_post_rem_zero", 0},
      [CLX_POST_INDEX] = {"msrt_post_index", 2},               [CLX_POST_FAULT_POSTED] = {"msrt_fault_posted", 0},
  };
  return clx_runtime_func(mod, POSTS[post].name, POSTS[post].nargs, false);
}

cl_val clx_alloc(ClCx *cx, uint32_t bytes) { return cl_call1(cx->fb, clx_runtime_func(cx->mod, "msrt_alloc", 1, true), (cl_val[]){clx_const(cx, bytes > 0 ? bytes : 1)}, 1); }

/* ---- static data and fault tables ---- */

static cl_data runtime_data(ClModule *mod, MsSpan name) {
  for (uint32_t i = 0; i < mod->nruntime; i++) if (ms_span_equal(mod->runtime[i].name, name)) return mod->runtime[i].data;
  if (mod->nruntime == mod->cap_runtime) { mod->cap_runtime = mod->cap_runtime == 0 ? 16 : mod->cap_runtime * 2; mod->runtime = ms_realloc(mod->runtime, mod->cap_runtime * sizeof *mod->runtime); }
  MsStrBuild text = ms_strbuild_new(); const cl_data data = cl_declare_data(mod->cl, clx_c_name(&text, name), CL_IMPORT, 1, 0);
  ms_strbuild_free(&text); mod->runtime[mod->nruntime++] = (struct ClRuntimeData){name, data}; return data;
}

static void clx_define_data(ClModule *mod) {
  const MirData *data = mod->data; const MirCgu *cgu = mod->cgu; MsStrBuild text = ms_strbuild_new();
  mod->syms = ms_alloc_zeroed((data->syms.len + 1) * sizeof(cl_data));
  if (!cgu->defines_data) {
    for (uint32_t i = 0; i < cgu->nref_data; i++) {
      const uint32_t idx = cgu->ref_data[i]; const MirDataSym *sym = &data->syms.ptr[idx];
      mod->syms[idx] = cl_declare_data(mod->cl, clx_c_name(&text, sym->name), CL_IMPORT, sym->writable ? 1 : 0, 0);
    }
    ms_strbuild_free(&text); return;
  }
  const cl_linkage linkage = mod->multi ? CL_EXPORT : CL_LOCAL;
  for (uint32_t idx = 0; idx < data->syms.len; idx++) mod->syms[idx] = cl_declare_data(mod->cl, clx_c_name(&text, data->syms.ptr[idx].name), linkage, data->syms.ptr[idx].writable ? 1 : 0, 0);
  for (uint32_t idx = 0; idx < data->syms.len; idx++) {
    const MirDataSym *sym = &data->syms.ptr[idx]; cl_reloc *relocs = ms_alloc((sym->nrelocs + 1) * sizeof(cl_reloc));
    for (uint32_t at = 0; at < sym->nrelocs; at++) {
      const MirReloc *r = &sym->relocs[at];
      relocs[at] = r->to.kind == MREF_DATA ? (cl_reloc){.offset = r->offset, .kind = 1, .target = mod->syms[r->to.index].id}
                   : r->to.kind == MREF_FUNC ? (cl_reloc){.offset = r->offset, .kind = 0, .target = mod->funcs[r->to.index].id}
                                             : (cl_reloc){.offset = r->offset, .kind = 1, .target = runtime_data(mod, r->to.runtime).id};
    }
    uint8_t *bytes = NULL;
    if (sym->bytes.len != 0) { bytes = ms_alloc_zeroed(sym->size > sym->bytes.len ? sym->size : sym->bytes.len); __builtin_memcpy(bytes, sym->bytes.ptr, sym->bytes.len); }
    cl_define_data(mod->cl, mod->syms[idx], bytes, sym->size, sym->align, relocs, sym->nrelocs);
    ms_free(bytes); ms_free(relocs);
  }
  ms_strbuild_free(&text);
}

static cl_val clx_ref_address(ClCx *cx, MirRef ref) {
  return ref.kind == MREF_DATA ? cl_data_addr(cx->fb, cx->mod->syms[ref.index])
       : ref.kind == MREF_FUNC ? cl_func_addr(cx->fb, cx->mod->funcs[ref.index]) : cl_data_addr(cx->fb, runtime_data(cx->mod, ref.runtime));
}

bool clx_data_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (inst->op == MOP_TypeDesc) {
    const MirRef ref = mir_data_desc(cx->mod->data, (MirTy)inst->imm.a);
    if (ref.kind == MREF_RUNTIME && ref.runtime.len == 0) { cx->why = "typedesc of a type the data table did not see"; return false; }
    clx_set(cx, inst->res, 0, clx_ref_address(cx, ref)); return true;
  }
  if (inst->op == MOP_Shape) {
    const MirRef ref = mir_data_shape(cx->mod->data, (MirTy)inst->imm.a);
    if (ref.kind == MREF_RUNTIME) { cx->why = "shape of a type the data table did not see"; return false; }
    clx_set(cx, inst->res, 0, clx_ref_address(cx, ref)); return true;
  }
  if (mir_lit_str(inst)) {
    bool is_static = false; uint64_t lo = 0, hi = 0; const uint32_t id = inst->imm.a;
    mir_str_lit_words(ms_names_span(&cx->module->strings, id), &is_static, &lo, &hi);
    if (!is_static) clx_set(cx, inst->res, 0, clx_const(cx, (int64_t)lo));
    else if (cx->mod->data->strings.ptr[id] == MIR_NONE) { cx->why = "str without static data"; return false; }
    else clx_set(cx, inst->res, 0, cl_data_addr(cx->fb, cx->mod->syms[cx->mod->data->strings.ptr[id]]));
    clx_set(cx, inst->res, 1, clx_const(cx, (int64_t)hi)); return true;
  }
  *handled = false; return true;
}

static bool clx_define_tables(ClModule *mod, const MirTableInfo *info, cl_data tables_data, MsStrBuild *why) {
  const MirModule *module = mod->module; const MirCgu *cgu = mod->cgu; const uint32_t nfuncs = cgu->nfuncs;
  if (cl_wait(mod->cl) != 0) { ms_strbuild_printf(why, "Cranelift: %s\n", cl_error(mod->cl)); return false; }
  MsArena arena = ms_arena_new(); MirFuncTable *funcs = MS_ARENA_NEW_ARRAY(&arena, MirFuncTable, (size_t)nfuncs + 1);
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li]; const MirFunc *func = &module->funcs.ptr[gfi];
    uint64_t offset = 0; uint32_t size = 0, count = 0; cl_func_info(mod->cl, mod->funcs[gfi], &offset, &size);
    const cl_code_range *found = cl_func_ranges(mod->cl, mod->funcs[gfi], &count);
    MirCodeRange *ranges = MS_ARENA_NEW_ARRAY(&arena, MirCodeRange, (size_t)count + 1);
    const uint32_t body_scope = info->first_body + li, fn_file = func->loc.file < module->files.len ? cgu->file_map[func->loc.file] : func->loc.file;
    for (uint32_t at = 0; at < count; at++) {
      const bool known = found[at].file != UINT32_MAX;
      ranges[at] = (MirCodeRange){.off = found[at].off, .file = known ? found[at].file : fn_file, .line = known ? found[at].line : func->loc.line,
                                  .scope = known && found[at].column != body_scope ? found[at].column : 0};
    }
    funcs[li] = (MirFuncTable){.name = info->display[li], .file = fn_file, .line = func->loc.line, .size = size, .ranges = ranges, .nranges = count};
  }
  MirTables tables; mir_fault_tables_files(&arena, module, cgu->files, cgu->nfiles, funcs, nfuncs, info->scopes, info->nscopes, &tables);
  cl_reloc *relocs = ms_alloc((MIR_TABLE_POINTERS + tables.npcs + 1) * sizeof(cl_reloc)); uint32_t nrelocs = 0;
  for (uint32_t at = 0; at < MIR_TABLE_POINTERS; at++) relocs[nrelocs++] = (cl_reloc){.offset = (uint32_t)tables.pointers[at].at, .kind = 1, .target = tables_data.id, .addend = (int64_t)tables.pointers[at].to};
  for (size_t at = 0; at < tables.npcs; at++) relocs[nrelocs++] = (cl_reloc){.offset = (uint32_t)tables.pcs[at].at, .kind = 0, .target = mod->funcs[cgu->funcs[tables.pcs[at].func]].id, .addend = (int64_t)tables.pcs[at].off};
  cl_define_data(mod->cl, tables_data, tables.blob, (uint32_t)tables.size, 8, relocs, nrelocs);
  ms_free(relocs); ms_arena_free(&arena); return true;
}

static void define_main(ClModule *mod, cl_fn *fb, const cl_data *tables) {
  cl *cl = mod->cl; cl_sig main_sig = cl_sig_new(cl), start_sig = cl_sig_new(cl);
  cl_sig_param(cl, main_sig, CL_I32, CL_EXT_NONE); cl_sig_param(cl, main_sig, CL_I64, CL_EXT_NONE); cl_sig_ret(cl, main_sig, CL_I32, CL_EXT_NONE);
  cl_sig_param(cl, start_sig, CL_I64, CL_EXT_NONE); cl_sig_param(cl, start_sig, CL_I64, CL_EXT_NONE);
  cl_sig_param(cl, start_sig, CL_I32, CL_EXT_NONE); cl_sig_param(cl, start_sig, CL_I64, CL_EXT_NONE); cl_sig_ret(cl, start_sig, CL_I32, CL_EXT_NONE);
  const cl_func main_func = cl_declare_func(cl, "main", main_sig, CL_EXPORT), start = cl_declare_func(cl, "msrt_start", start_sig, CL_IMPORT);
  cl_fn_begin(fb, main_func); const cl_block entry = cl_entry(fb);
  cl_val args[4] = {cl_func_addr(fb, mod->funcs[mod->module->entry]), tables != NULL ? cl_data_addr(fb, *tables) : cl_i64const(fb, 0), cl_block_param(fb, entry, 0), cl_block_param(fb, entry, 1)};
  cl_ret1(fb, cl_call1(fb, start, args, 4)); cl_seal_all(fb); cl_fn_end(fb);
}

bool clx_emit_cgu(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi, const ClOptions *options, MsStrBuild *object, MsStrBuild *why) {
  MirLayouts layouts; mir_layouts_init(&layouts, module);
  ClModule mod = {.module = module, .data = data, .cgu = cgu, .multi = multi, .layouts = &layouts};
  char threads[16] = "1"; if (!multi && options->threads != 0) (void)snprintf(threads, sizeof threads, "%u", options->threads);
  const char *const keys[] = {"opt_level", "threads"}, *vals[] = {"speed", threads};
  mod.cl = cl_new(NULL, multi || options->threads != 0 ? 2 : 1, keys, vals);
  if (mod.cl == NULL) { ms_strbuild_printf(why, "Cranelift: %s", cl_error(NULL)); mir_layouts_free(&layouts); return false; }
  const uint32_t nfuncs = cgu->nfuncs;
  mod.funcs = ms_alloc_zeroed((module->funcs.len + 1) * sizeof(cl_func));
  mod.externs = ms_alloc_zeroed((module->externs.len + 1) * sizeof(cl_func));
  mod.extern_made = ms_alloc_zeroed(module->externs.len + 1);
  uint32_t *scope_base = ms_alloc((nfuncs + 1) * sizeof(uint32_t)), total_scopes = 0;
  ClCx cx = scratch_cx(&mod); MsStrBuild text = ms_strbuild_new();
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li]; const MirFunc *func = &module->funcs.ptr[gfi];
    scope_base[li] = total_scopes; total_scopes += (uint32_t)func->scopes.len;
    const bool exported = multi || options->export_all || func->linkage == ML_EXPORT || module->entry == gfi;
    cx.func = func; mod.funcs[gfi] = cl_declare_func(mod.cl, clx_c_name(&text, ms_names_span(&module->names, func->name)), function_sig(&cx, func), exported ? CL_EXPORT : CL_LOCAL);
    if (options->places) cl_func_name(mod.cl, mod.funcs[gfi], clx_c_name(&text, ms_names_span(&module->names, func->display != MS_NAME_EMPTY ? func->display : func->name)));
  }
  for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
    const uint32_t gfi = cgu->ref_funcs[ri]; cx.func = &module->funcs.ptr[gfi];
    mod.funcs[gfi] = cl_declare_func(mod.cl, clx_c_name(&text, ms_names_span(&module->names, cx.func->name)), function_sig(&cx, cx.func), CL_IMPORT);
  }
  clx_define_data(&mod);
  if (options->places) for (uint32_t f = 0; f < cgu->nfiles; f++) cl_dwarf_file(mod.cl, f, clx_c_name(&text, cgu->files[f]));
  const MirTableInfo *table_info = options->tables != NULL ? &cgu->tables : NULL; cl_data tables_data = {0}, main_tables = {0};
  if (table_info != NULL) {
    tables_data = cl_declare_data(mod.cl, clx_c_name(&text, cgu->table_symbol), CL_EXPORT, 0, 0);
    main_tables = multi && cgu->defines_main ? cl_declare_data(mod.cl, "ms_tables", CL_IMPORT, 0, 0) : tables_data;
  }
  bool ok = true; cl_fn *fb = cl_fn_new(mod.cl); cx.fb = fb; cx.places = options->places; cx.wide_leaves = options->wide_leaves;
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li]; cx.func = &module->funcs.ptr[gfi]; cx.index = gfi; cx.why = NULL; cx.scope_base = scope_base[li]; cx.body_scope = total_scopes + li + 1;
    if (clx_lower_function(&cx)) continue;
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name)); ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : cl_fn_error(fb)); ok = false;
  }
  if (ok && cgu->defines_main && module->entry != MIR_NONE) define_main(&mod, fb, table_info != NULL ? &main_tables : NULL);
  cl_fn_free(fb);
  if (ok && table_info != NULL) ok = clx_define_tables(&mod, table_info, tables_data, why);
  if (ok) {
    size_t size = 0; const uint8_t *bytes = cl_finish(mod.cl, &size);
    if (bytes == NULL) { ms_strbuild_printf(why, "Cranelift: %s\n", cl_error(mod.cl)); ok = false; } else ms_strbuild_append(object, ms_span_of(bytes, size));
  }
  ms_free(mod.syms); ms_free(mod.runtime); cl_free(mod.cl); ms_strbuild_free(&text);
  ms_free(scope_base); ms_free(mod.funcs); ms_free(mod.externs); ms_free(mod.extern_made); ms_free(mod.named); mir_layouts_free(&layouts);
  return ok;
}

enum { CL_TABLES_SET_VERSION = 4 };
bool clx_emit_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *object, MsStrBuild *why) {
  const char *const keys[] = {"opt_level", "threads"}, *const vals[] = {"none", "1"};
  cl *c = cl_new(NULL, 2, keys, vals); if (c == NULL) { ms_strbuild_printf(why, "Cranelift: %s", cl_error(NULL)); return false; }
  MsStrBuild text = ms_strbuild_new(); const cl_data set_sym = cl_declare_data(c, "ms_tables", CL_EXPORT, 0, 0);
  const uint32_t blob_size = 8u + count * 8u; uint8_t *blob = ms_alloc_zeroed(blob_size);
  for (unsigned i = 0; i < 4; i++) { blob[i] = (uint8_t)((uint32_t)CL_TABLES_SET_VERSION >> (8 * i)); blob[4 + i] = (uint8_t)(count >> (8 * i)); }
  cl_reloc *relocs = ms_alloc((count + 1) * sizeof *relocs);
  for (uint32_t i = 0; i < count; i++) relocs[i] = (cl_reloc){.offset = 8u + i * 8u, .kind = 1, .target = cl_declare_data(c, clx_c_name(&text, table_symbols[i]), CL_IMPORT, 0, 0).id};
  cl_define_data(c, set_sym, blob, blob_size, 8, relocs, count);
  size_t size = 0; const uint8_t *bytes = cl_finish(c, &size); bool ok = bytes != NULL;
  if (!ok) ms_strbuild_printf(why, "Cranelift: %s\n", cl_error(c)); else ms_strbuild_append(object, ms_span_of(bytes, size));
  ms_free(relocs); ms_free(blob); ms_strbuild_free(&text); cl_free(c); return ok;
}

/* ---- records (inline and indirect) ---- */

static void store_field(ClCx *cx, const MirRecordBlock *block, cl_val base, uint32_t field, MirValue value) {
  const uint32_t count = (uint32_t)clx_value_leaves(cx, value).len;
  for (uint32_t l = 0; l < count; l++) { const uint32_t slot = block->starts[field] + l; clx_store_leaf(cx, (MirLeaf)block->leaves.ptr[slot], value, l, base, (int32_t)block->offsets[slot]); }
}

static cl_val header_store(ClCx *cx, MirValue value) {
  cl_fn *f = cx->fb; cl_val either = cl_bor(f, clx_get(cx, value, 0), clx_get(cx, value, MIR_MAP_WORDS - 1));
  const ClIf branch = clx_if_begin(cx, cl_icmp(f, CL_NE, either, clx_const(cx, 0)), 1);
  cl_val header = clx_alloc(cx, MIR_MAP_WORDS * 8), joined[CLX_IF_WORDS];
  for (uint32_t w = 0; w < MIR_MAP_WORDS; w++) cl_store(f, CL_NOTRAP, clx_get(cx, value, w), header, (int32_t)(w * 8));
  clx_if_end(cx, &branch, &header, joined); return joined[0];
}

static void free_header(ClCx *cx, cl_val base, int32_t offset) {
  cl_fn *f = cx->fb; cl_val header = cl_load(f, CL_I64, CL_NOTRAP, base, offset), joined[CLX_IF_WORDS];
  const ClIf branch = clx_if_begin(cx, cl_icmp(f, CL_NE, header, clx_const(cx, 0)), 0);
  cl_call(f, clx_runtime_func(cx->mod, "msrt_free", 1, false), &header, 1, NULL); clx_if_end(cx, &branch, NULL, joined);
}

bool clx_record_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_TypeNew:
    if (mir_is_indirect_record(cx->module, clx_value_type(cx, inst->res))) {
      const MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, clx_value_type(cx, inst->res))->id);
      const cl_val base = clx_alloc(cx, block.size); clx_set(cx, inst->res, 0, base);
      for (uint32_t f = 0; f < inst->nargs; f++) {
        if (!block.boxed[f]) store_field(cx, &block, base, f, inst->args[f]);
        else cl_store(cx->fb, CL_NOTRAP, header_store(cx, inst->args[f]), base, (int32_t)block.offsets[block.starts[f]]);
      }
      return true;
    }
    for (uint32_t arg = 0, at = 0; arg < inst->nargs; arg++) { const uint32_t c = (uint32_t)clx_value_leaves(cx, inst->args[arg]).len; clx_copy_run(cx, inst->res, at, inst->args[arg], 0, c); at += c; }
    return true;
  case MOP_TypeGet:
    if (mir_is_indirect_record(cx->module, clx_value_type(cx, inst->args[0]))) {
      const MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]))->id);
      const cl_val base = clx_arg(cx, inst, 0); const uint32_t f = inst->imm.b;
      if (block.boxed[f]) {
        cl_fn *fn = cx->fb; cl_val hdr = cl_load(fn, CL_I64, CL_NOTRAP, base, (int32_t)block.offsets[block.starts[f]]), words[MIR_MAP_WORDS], joined[CLX_IF_WORDS];
        const ClIf branch = clx_if_begin(cx, cl_icmp(fn, CL_NE, hdr, clx_const(cx, 0)), MIR_MAP_WORDS);
        for (uint32_t w = 0; w < MIR_MAP_WORDS; w++) words[w] = cl_load(fn, CL_I64, CL_NOTRAP, hdr, (int32_t)(w * 8));
        clx_if_end(cx, &branch, words, joined); for (uint32_t w = 0; w < MIR_MAP_WORDS; w++) clx_set(cx, inst->res, w, joined[w]); return true;
      }
      const uint32_t count = (uint32_t)clx_leaves(cx, block.def->fields[f].ty).len;
      for (uint32_t l = 0; l < count; l++) { const uint32_t s = block.starts[f] + l; clx_load_leaf(cx, (MirLeaf)block.leaves.ptr[s], inst->res, l, base, (int32_t)block.offsets[s]); }
      return true;
    }
    { uint32_t start = 0, count = 0; (void)mir_record_field_span(cx->layouts, clx_value_type(cx, inst->args[0]), inst->imm.b, &start, &count); clx_copy_run(cx, inst->res, 0, inst->args[0], start, count); return true; }
  case MOP_TypeSet:
    if (mir_is_indirect_record(cx->module, clx_value_type(cx, inst->args[0]))) {
      const MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]))->id);
      const cl_val base = clx_arg(cx, inst, 0); const uint32_t f = inst->imm.b;
      if (block.boxed[f]) { const int32_t slot = (int32_t)block.offsets[block.starts[f]]; free_header(cx, base, slot); cl_store(cx->fb, CL_NOTRAP, header_store(cx, inst->args[1]), base, slot); }
      else store_field(cx, &block, base, f, inst->args[1]);
      clx_set(cx, inst->res, 0, base); return true;
    }
    {
      const uint32_t total = (uint32_t)clx_value_leaves(cx, inst->args[0]).len; uint32_t start = 0, count = 0;
      (void)mir_record_field_span(cx->layouts, clx_value_type(cx, inst->args[0]), inst->imm.b, &start, &count);
      clx_copy_run(cx, inst->res, 0, inst->args[0], 0, start); clx_copy_run(cx, inst->res, start, inst->args[1], 0, count);
      clx_copy_run(cx, inst->res, start + count, inst->args[0], start + count, total - start - count); return true;
    }
  case MOP_Free:
    if (inst->imm.tag != MI_NONE) { const MirRecordBlock block = mir_record_block(cx->layouts, inst->imm.a); free_header(cx, clx_arg(cx, inst, 0), (int32_t)block.offsets[block.starts[inst->imm.b]]); return true; }
    break;
  default: break;
  }
  *handled = false; return true;
}

/* ---- unchecked lists ---- */

static cl_val element_base(ClCx *cx, MirValue list, cl_val index, uint32_t size) { return cl_iadd(cx->fb, clx_get(cx, list, 0), cl_imul(cx->fb, index, clx_const(cx, size))); }
static void copy_list_base(ClCx *cx, const MirInst *inst, MirValue from) { clx_copy_leaf(cx, inst->res, 0, from, 0); clx_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, from, MIR_LIST_CAP_LEAF); }

bool clx_list_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true; cl_fn *f = cx->fb;
  switch ((MirOp)inst->op) {
  case MOP_ListNew: {
    const uint32_t size = mir_list_elem_size(cx->layouts, clx_value_type(cx, inst->res)); const cl_val cap = clx_arg(cx, inst, 0);
    const ClIf branch = clx_if_begin(cx, cl_icmp(f, CL_NE, cap, clx_const(cx, 0)), 1);
    cl_val blk = cl_call1(f, clx_runtime_func(cx->mod, "msrt_alloc", 1, true), (cl_val[]){cl_imul(f, cap, clx_const(cx, size > 0 ? size : 1))}, 1), joined[CLX_IF_WORDS];
    clx_if_end(cx, &branch, &blk, joined);
    clx_set(cx, inst->res, 0, joined[0]); clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, clx_const(cx, 0)); clx_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[0], 0); return true;
  }
  case MOP_ListLit: {
    const uint32_t size = mir_list_elem_size(cx->layouts, clx_value_type(cx, inst->res));
    if (inst->nargs == 0) { for (uint32_t l = 0; l < 3; l++) clx_set(cx, inst->res, l, clx_const(cx, 0)); return true; }
    const cl_val blk = clx_alloc(cx, inst->nargs * (size > 0 ? size : 1)); clx_set(cx, inst->res, 0, blk);
    for (uint32_t arg = 0; arg < inst->nargs; arg++) clx_leaves_at(cx, inst->args[arg], cl_iadd(f, blk, clx_const(cx, arg * size)), false);
    clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, clx_const(cx, inst->nargs)); clx_set(cx, inst->res, MIR_LIST_CAP_LEAF, clx_const(cx, inst->nargs)); return true;
  }
  case MOP_ListSetU: case MOP_ListPushU: case MOP_ListDropLast: case MOP_ListGrow: {
    const uint32_t size = mir_list_elem_size(cx->layouts, clx_value_type(cx, inst->args[0]));
    if (inst->op == MOP_ListGrow) {
      const cl_val old = cl_select(f, cl_icmp(f, CL_EQ, clx_get(cx, inst->args[0], MIR_LIST_CAP_LEAF), clx_const(cx, 0)), clx_const(cx, 0), clx_get(cx, inst->args[0], 0));
      const cl_val bytes = cl_imul(f, clx_arg(cx, inst, 1), clx_const(cx, size > 0 ? size : 1));
      clx_set(cx, inst->res, 0, cl_call1(f, clx_runtime_func(cx->mod, "msrt_realloc", 2, true), (cl_val[]){old, bytes}, 2));
      clx_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF); clx_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[1], 0); return true;
    }
    copy_list_base(cx, inst, inst->args[0]);
    if (inst->op == MOP_ListSetU) { clx_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF); clx_leaves_at(cx, inst->args[2], element_base(cx, inst->args[0], clx_get(cx, inst->args[1], 0), size), false); }
    else if (inst->op == MOP_ListPushU) { clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, cl_iadd(f, clx_get(cx, inst->args[0], MIR_LIST_LEN_LEAF), clx_const(cx, 1))); clx_leaves_at(cx, inst->args[1], element_base(cx, inst->args[0], clx_get(cx, inst->args[0], MIR_LIST_LEN_LEAF), size), false); }
    else clx_set(cx, inst->res, MIR_LIST_LEN_LEAF, cl_isub(f, clx_get(cx, inst->args[0], MIR_LIST_LEN_LEAF), clx_const(cx, 1)));
    return true;
  }
  case MOP_ListGetU: case MOP_ListTake: case MOP_ListAddrU: {
    const MirTy elem = mir_list_elem(cx->module, clx_value_type(cx, inst->args[0]));
    const cl_val at = element_base(cx, inst->args[0], clx_get(cx, inst->args[1], 0), mir_type_mem(cx->layouts, elem).size);
    if (inst->op == MOP_ListAddrU) clx_set(cx, inst->res, 0, at); else clx_leaves_at(cx, inst->res, at, true);
    return true;
  }
  case MOP_Leaf: clx_copy_leaf(cx, inst->res, 0, inst->args[0], mir_word_leaf((MirWord)inst->imm.a)); return true;
  default: *handled = false; return true;
  }
}

/* ---- one-sided branches, wide cells, function lowering (formerly cl_func.c) ---- */

ClIf clx_if_begin(ClCx *cx, cl_val condition, uint32_t words) {
  cl_fn *f = cx->fb; ClIf branch = {.then = cl_block_new(f), .join = cl_block_new(f), .words = words};
  cl_val fixed[CLX_IF_WORDS], *zeros = words <= CLX_IF_WORDS ? fixed : ms_alloc(words * sizeof *zeros);
  for (uint32_t w = 0; w < words; w++) { (void)cl_block_param_add(f, branch.join, CL_I64); zeros[w] = clx_const(cx, 0); }
  cl_brif(f, condition, branch.then, NULL, 0, branch.join, zeros, words);
  if (zeros != fixed) ms_free(zeros);
  cl_enter(f, branch.then); cx->cur = branch.then; return branch;
}

void clx_if_end(ClCx *cx, const ClIf *branch, const cl_val *values, cl_val *joined) {
  cl_fn *f = cx->fb; cl_jump(f, branch->join, values, branch->words); cl_enter(f, branch->join); cx->cur = branch->join;
  for (uint32_t w = 0; w < branch->words; w++) joined[w] = cl_block_param(f, branch->join, w);
}

/* ---- stack cells for wide values ---- */

static void note_use(ClCx *cx, MirValue value, uint32_t block, uint32_t at) {
  ClCell *cell = &cx->cells[value]; if (!cell->wide) return;
  if (cell->def_block != block + 1) cell->local = false; else if (at > cell->last_use) cell->last_use = at;
}

static void clx_cell_define(ClCx *cx, MirValue value) {
  ClCell *cell = &cx->cells[value]; const uint32_t bytes = cell->bytes < 8 ? 8 : cell->bytes; uint32_t at = 0;
  while (at < cx->npool && (cx->pool[at].busy || cx->pool[at].bytes != bytes)) at++;
  if (at == cx->npool) {
    if (cx->npool == cx->cap_pool) { cx->cap_pool = cx->cap_pool == 0 ? 8 : cx->cap_pool * 2; cx->pool = ms_realloc(cx->pool, cx->cap_pool * sizeof *cx->pool); }
    cx->pool[cx->npool++] = (struct ClPooled){.slot = cl_stack_slot(cx->fb, bytes, 3), .bytes = bytes};
  }
  cx->pool[at].busy = true; cell->slot = cx->pool[at].slot; cell->is_slot = cell->made = true;
}

static void clx_plan_cells(ClCx *cx) {
  cx->cells = NULL; if (cx->wide_leaves == 0) return;
  const MirFunc *func = cx->func; ClCell *cells = MS_ARENA_NEW_ARRAY(cx->arena, ClCell, func->values.len + 1);
  for (uint32_t v = 0; v < func->values.len; v++) {
    const MsSpan leaves = clx_value_leaves(cx, v); if (leaves.len <= cx->wide_leaves) continue;
    cells[v].offsets = MS_ARENA_NEW_ARRAY(cx->arena, uint32_t, leaves.len + 1);
    cells[v].bytes = mir_type_layout(cx->layouts, clx_value_type(cx, v), cells[v].offsets).size; cells[v].wide = true;
  }
  cx->cells = cells;
  for (uint32_t b = 0; b < func->blocks.len; b++)
    for (uint32_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
      const MirValue res = func->blocks.ptr[b].insts.ptr[i].res;
      if (res != MIR_NONE && cx->cells[res].wide) { cx->cells[res].local = true; cx->cells[res].def_block = b + 1; cx->cells[res].last_use = i; }
    }
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirInst *inst = &data->insts.ptr[i];
      for (uint32_t arg = 0; arg < inst->nargs; arg++) note_use(cx, inst->args[arg], b, i);
      if (inst->op == MOP_PtrOf && cx->cells[inst->args[0]].wide) cx->cells[inst->args[0]].local = false;
    }
    const MirTerm *term = &data->term; const uint32_t end = (uint32_t)data->insts.len;
    if (term->value != MIR_NONE) note_use(cx, term->value, b, end);
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *edge = mir_term_target_const(term, t);
      for (uint32_t arg = 0; arg < edge->nargs; arg++) note_use(cx, edge->args[arg], b, end);
    }
  }
}

cl_val clx_cell(ClCx *cx, MirValue value) {
  ClCell *cell = &cx->cells[value];
  if (!cell->made) { cell->slot = cl_stack_slot(cx->fb, cell->bytes < 8 ? 8 : cell->bytes, 3); cell->is_slot = cell->made = true; }
  return cell->is_slot ? cl_stack_addr(cx->fb, cell->slot, 0) : cell->addr;
}

static cl_val plus(ClCx *cx, cl_val base, uint32_t offset) { return offset == 0 ? base : cl_iadd(cx->fb, base, clx_const(cx, offset)); }
static uint32_t run_end(const uint32_t *offsets, MsSpan leaves, uint32_t at, uint32_t end) {
  uint32_t next = at + 1; while (next < end && offsets[next] == offsets[next - 1] + mir_leaf_size((MirLeaf)leaves.ptr[next - 1])) next++; return next;
}
static uint32_t run_bytes(const uint32_t *offsets, MsSpan leaves, uint32_t at, uint32_t next) { return offsets[next - 1] + mir_leaf_size((MirLeaf)leaves.ptr[next - 1]) - offsets[at]; }

void clx_copy_cell_bytes(ClCx *cx, MirValue value, cl_val base, bool load) {
  const MsSpan leaves = clx_value_leaves(cx, value); const uint32_t *offsets = cx->cells[value].offsets; const cl_val cell = clx_cell(cx, value);
  for (uint32_t at = 0; at < leaves.len;) {
    const uint32_t next = run_end(offsets, leaves, at, (uint32_t)leaves.len), bytes = run_bytes(offsets, leaves, at, next);
    const cl_val a = plus(cx, cell, offsets[at]), b = plus(cx, base, offsets[at]);
    if (load) cl_copy(cx->fb, a, b, bytes); else cl_copy(cx->fb, b, a, bytes);
    at = next;
  }
}

void clx_copy_run(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count) {
  if (count == 0) return;
  bool same = clx_is_wide(cx, dst) && clx_is_wide(cx, src);
  if (same) {
    const MsSpan dl = clx_value_leaves(cx, dst), sl = clx_value_leaves(cx, src);
    const uint32_t *doff = cx->cells[dst].offsets, *soff = cx->cells[src].offsets;
    for (uint32_t i = 0; i < count && same; i++) same = dl.ptr[to + i] == sl.ptr[from + i] && doff[to + i] - doff[to] == soff[from + i] - soff[from];
  }
  if (!same) { for (uint32_t i = 0; i < count; i++) clx_copy_leaf(cx, dst, to + i, src, from + i); return; }
  const MsSpan leaves = clx_value_leaves(cx, dst); const uint32_t *doff = cx->cells[dst].offsets, *soff = cx->cells[src].offsets;
  const cl_val dcell = clx_cell(cx, dst), scell = clx_cell(cx, src);
  for (uint32_t at = to; at < to + count;) {
    const uint32_t next = run_end(doff, leaves, at, to + count);
    cl_copy(cx->fb, plus(cx, dcell, doff[at]), plus(cx, scell, soff[from + (at - to)]), run_bytes(doff, leaves, at, next)); at = next;
  }
}

void clx_zero_run(ClCx *cx, MirValue dst, uint32_t from, uint32_t count) {
  const MsSpan leaves = clx_value_leaves(cx, dst);
  if (!clx_is_wide(cx, dst)) { for (uint32_t i = 0; i < count; i++) clx_zero_leaf(cx, dst, from + i, (MirLeaf)leaves.ptr[from + i]); return; }
  const uint32_t *offsets = cx->cells[dst].offsets; const cl_val cell = clx_cell(cx, dst);
  for (uint32_t at = from; at < from + count;) {
    const uint32_t next = run_end(offsets, leaves, at, from + count);
    cl_fill(cx->fb, plus(cx, cell, offsets[at]), 0, run_bytes(offsets, leaves, at, next)); at = next;
  }
}

/* ---- alternatives and optionals ---- */

#define NONE_STRING_WORD ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT)

static void alt_retag(ClCx *cx, const MirInst *inst, bool to_variant) {
  cl_fn *f = cx->fb; const MsSpan from = clx_value_leaves(cx, inst->args[0]), to = clx_value_leaves(cx, inst->res);
  cl_val tag = clx_get(cx, inst->args[0], 0);
  if (clx_reg_type((MirLeaf)from.ptr[0]) == CL_I8) tag = cl_cast(f, CL_UEXTEND, CL_I64, tag);
  cl_val moved = to_variant ? cl_ishl(f, tag, clx_const(cx, 1)) : cl_cast(f, CL_UEXTEND, CL_I64, cl_icmp(f, CL_NE, tag, clx_const(cx, 0)));
  if (clx_reg_type((MirLeaf)to.ptr[0]) == CL_I8) moved = cl_cast(f, CL_IREDUCE, CL_I8, moved);
  clx_set(cx, inst->res, 0, moved); clx_copy_run(cx, inst->res, 1, inst->args[0], 1, (uint32_t)to.len - 1);
}

bool clx_alt_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_AltNew: case MOP_AltView: {
    const MirShape *shape = mir_shape(cx->layouts, clx_value_type(cx, inst->res));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a); const uint32_t ci = inst->imm.b;
    const bool unit = fields->case_start[ci + 1] == fields->case_start[ci];
    if (shape->alt == MIR_ALT_BOXED) {
      if (unit && shape->niche == MIR_NICHE_CELL) { clx_set(cx, inst->res, 0, clx_const(cx, 0)); return true; }
      if (unit) {
        const uint32_t sym = mir_data_unit(cx->mod->data, inst->imm.a, ci);
        if (sym == MIR_NONE) { cx->why = "alt.new without a unit block"; return false; }
        clx_set(cx, inst->res, 0, cl_data_addr(cx->fb, cx->mod->syms[sym])); return true;
      }
      uint32_t *offsets = mir_block_offsets(cx->arena, shape); const cl_val base = clx_alloc(cx, mir_block_size(shape)); clx_set(cx, inst->res, 0, base);
      if (shape->niche == MIR_NICHE_NONE) cl_store(cx->fb, CL_NOTRAP, clx_const(cx, ci), base, (int32_t)offsets[0]);
      const uint32_t first = fields->case_start[ci];
      for (uint32_t f = first; f < fields->case_start[ci + 1]; f++)
        for (uint32_t l = 0; l < fields->fields[f].nleaves; l++) {
          const uint32_t s = fields->fields[f].leaves[l]; clx_store_leaf(cx, (MirLeaf)shape->block.ptr[s], inst->args[f - first], l, base, (int32_t)offsets[s]);
        }
      return true;
    }
    const MsSpan leaves = clx_value_leaves(cx, inst->res); uint32_t l = 0;
    if (shape->niche == MIR_NICHE_NONE) { clx_set(cx, inst->res, 0, clx_reg_type((MirLeaf)leaves.ptr[0]) == CL_I8 ? cl_iconst(cx->fb, CL_I8, ci) : clx_const(cx, ci)); l = 1; }
    for (; l < leaves.len; l++) {
      uint32_t operand = 0, source = 0;
      if (mir_alt_slot_source(fields, ci, l, &operand, &source)) clx_copy_leaf(cx, inst->res, l, inst->args[operand], source);
      else if (shape->niche == MIR_NICHE_STR && l == 1) clx_set(cx, inst->res, 1, clx_const(cx, (int64_t)NONE_STRING_WORD));
      else clx_zero_leaf(cx, inst->res, l, (MirLeaf)leaves.ptr[l]);
    }
    return true;
  }
  case MOP_AltGet: case MOP_AltTake: {
    const MirShape *shape = mir_shape(cx->layouts, clx_value_type(cx, inst->args[0]));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    const MirAltField *field = &fields->fields[fields->case_start[inst->imm.b] + inst->imm.c];
    if (shape->alt != MIR_ALT_BOXED) { for (uint32_t l = 0; l < field->nleaves; l++) clx_copy_leaf(cx, inst->res, l, inst->args[0], field->leaves[l]); return true; }
    uint32_t *offsets = mir_block_offsets(cx->arena, shape); const cl_val base = clx_arg(cx, inst, 0);
    for (uint32_t l = 0; l < field->nleaves; l++) { const uint32_t s = field->leaves[l]; clx_load_leaf(cx, (MirLeaf)shape->block.ptr[s], inst->res, l, base, (int32_t)offsets[s]); }
    return true;
  }
  case MOP_AltTag: {
    cl_fn *f = cx->fb; const MirValue src = inst->args[0]; const MirShape *shape = mir_shape(cx->layouts, clx_value_type(cx, src)); cl_val tag;
    if (shape->niche == MIR_NICHE_STR) tag = cl_cast(f, CL_UEXTEND, CL_I64, cl_icmp(f, CL_NE, cl_bor(f, clx_get(cx, src, 0), cl_bxor(f, clx_get(cx, src, 1), clx_const(cx, (int64_t)NONE_STRING_WORD))), clx_const(cx, 0)));
    else if (shape->niche != MIR_NICHE_NONE) tag = cl_cast(f, CL_UEXTEND, CL_I64, cl_icmp(f, CL_NE, clx_get(cx, src, 0), clx_const(cx, 0)));
    else if (shape->alt == MIR_ALT_BOXED) tag = cl_load(f, CL_I64, CL_NOTRAP, clx_arg(cx, inst, 0), 0);
    else { tag = clx_get(cx, src, 0); if (clx_reg_type((MirLeaf)shape->leaves.ptr[0]) == CL_I8) tag = cl_cast(f, CL_UEXTEND, CL_I64, tag); }
    clx_set(cx, inst->res, 0, tag); return true;
  }
  case MOP_AltPlain: {
    const MirTyData *from = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0])), *to = mir_ty_data(cx->module, clx_value_type(cx, inst->res));
    if (from->kind == MK_ALT && to->kind == MK_ALT && cx->module->alts.ptr[from->id].ncases != cx->module->alts.ptr[to->id].ncases) alt_retag(cx, inst, false);
    else clx_copy_run(cx, inst->res, 0, inst->args[0], 0, (uint32_t)clx_value_leaves(cx, inst->res).len);
    return true;
  }
  case MOP_AltBorrow: alt_retag(cx, inst, true); return true;
  default: *handled = false; return true;
  }
}

/* ---- block edges, terminators, instructions, function driver ---- */

static uint32_t arg_words(ClCx *cx, MirValue arg) { return clx_is_wide(cx, arg) ? 1 : (uint32_t)clx_value_leaves(cx, arg).len; }

static uint32_t edge_values(ClCx *cx, const MirTarget *target, cl_val **out) {
  uint32_t count = 0, at = 0; for (uint32_t arg = 0; arg < target->nargs; arg++) count += arg_words(cx, target->args[arg]);
  cl_val *values = ms_alloc((count + 1) * sizeof(cl_val)); const MirBlockData *dst = &cx->func->blocks.ptr[target->block];
  for (uint32_t arg = 0; arg < target->nargs; arg++) {
    const MirValue value = target->args[arg];
    if (clx_is_wide(cx, value)) {
      cl_val addr = clx_cell(cx, value); bool is_param = false;
      for (uint32_t p = 0; p < dst->params.len && !is_param; p++) is_param = dst->params.ptr[p].value == value;
      if (is_param) {
        const uint32_t tat = cx->temps_used++;
        if (tat == cx->ntemps) {
          if (cx->ntemps == cx->cap_temps) { cx->cap_temps = cx->cap_temps == 0 ? 4 : cx->cap_temps * 2; cx->temps = ms_realloc(cx->temps, cx->cap_temps * sizeof *cx->temps); }
          cx->temps[cx->ntemps++] = (struct ClTemp){.bytes = 0};
        }
        const uint32_t bytes = cx->cells[value].bytes;
        if (cx->temps[tat].bytes < bytes) { cx->temps[tat].slot = cl_stack_slot(cx->fb, bytes < 8 ? 8 : bytes, 3); cx->temps[tat].bytes = bytes; }
        const cl_val copy = cl_stack_addr(cx->fb, cx->temps[tat].slot, 0); cl_copy(cx->fb, copy, addr, bytes); addr = copy;
      }
      values[at++] = addr; continue;
    }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, value).len;
    for (uint32_t l = 0; l < leaves; l++) values[at++] = clx_get(cx, value, l);
  }
  *out = values; return count;
}

static void jump_to(ClCx *cx, const MirTarget *target) { cl_val *v = NULL; const uint32_t n = edge_values(cx, target, &v); cl_jump(cx->fb, cx->blocks[target->block], v, n); ms_free(v); }

static cl_block switch_edge(ClCx *cx, const MirTarget *target) {
  uint32_t leaves = 0; for (uint32_t arg = 0; arg < target->nargs; arg++) leaves += arg_words(cx, target->args[arg]);
  if (leaves == 0) return cx->blocks[target->block];
  const cl_block trampoline = cl_block_new(cx->fb); cl_enter(cx->fb, trampoline); jump_to(cx, target); return trampoline;
}

static bool lower_terminator(ClCx *cx, const MirTerm *term) {
  cl_fn *f = cx->fb; cx->temps_used = 0;
  switch ((MirTermKind)term->kind) {
  case MT_BR: jump_to(cx, &term->a); return true;
  case MT_CONDBR: {
    cl_val *tv = NULL, *ev = NULL; const uint32_t tc = edge_values(cx, &term->a, &tv), ec = edge_values(cx, &term->b, &ev);
    cl_brif(f, clx_get(cx, term->value, 0), cx->blocks[term->a.block], tv, tc, cx->blocks[term->b.block], ev, ec);
    ms_free(tv); ms_free(ev); return true;
  }
  case MT_SWITCH: {
    uint64_t *keys = ms_alloc((term->ncases + 1) * sizeof(uint64_t)); cl_block *targets = ms_alloc((term->ncases + 1) * sizeof(cl_block));
    for (uint32_t i = 0; i < term->ncases; i++) { keys[i] = (uint64_t)term->cases[i].value; targets[i] = switch_edge(cx, &term->cases[i].target); }
    const cl_block fallback = switch_edge(cx, &term->b); cl_enter(f, cx->cur);
    cl_switch(f, clx_get(cx, term->value, 0), fallback, keys, targets, term->ncases); ms_free(keys); ms_free(targets); return true;
  }
  case MT_RET: {
    const uint32_t leaves = term->value == MIR_NONE ? 0 : (uint32_t)clx_value_leaves(cx, term->value).len;
    if (leaves == 1) cl_ret1(f, clx_get(cx, term->value, 0)); else { if (leaves > 1) clx_leaves_at(cx, term->value, cx->result_area, false); cl_ret0(f); }
    return true;
  }
  case MT_UNREACHABLE: cl_trap(f, 2); return true;
  case MT_FAULT: if (term->fault == MF_POSTED) cl_call(f, clx_post_func(cx->mod, CLX_POST_FAULT_POSTED), NULL, 0, NULL); cl_trap(f, 2); return true;
  default: cx->why = "terminator"; return false;
  }
}

static void set_place(ClCx *cx, MirLoc loc, uint32_t body) {
  const bool known = !mir_loc_none(loc) && loc.line != 0; uint32_t file = known && loc.file != MIR_NONE ? loc.file : cx->func->loc.file;
  if (file < cx->module->files.len) file = cx->mod->cgu->file_map[file];
  cl_srcloc(cx->fb, file, known ? loc.line : body, known && loc.scope != 0 ? cx->scope_base + loc.scope : cx->body_scope);
}

static bool lower_instruction(ClCx *cx, const MirInst *inst) {
  typedef bool (*OpFn)(ClCx *, const MirInst *, bool *);
  static const OpFn ops[] = {clx_scalar_op, clx_vector_op, clx_checked_op, clx_record_op, clx_data_op, clx_alt_op,
                             clx_list_op, clx_closure_op, clx_iface_op, clx_string_op, clx_memory_op, clx_call_op};
  bool handled = false, ok = true;
  for (size_t i = 0; i < MS_COUNT_OF(ops) && !handled; i++) ok = ops[i](cx, inst, &handled);
  if (!handled) { cx->why = mir_op_info[inst->op].name; return false; }
  if (!ok) return false;
  int64_t lo = 0, hi = 0; if (!mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi)) return true;
  cl_fn *f = cx->fb; cl_val r = clx_get(cx, inst->res, 0);
  clx_fault_if(cx, cl_bor(f, cl_icmp(f, CL_SLT, r, clx_const(cx, lo)), cl_icmp(f, CL_SGT, r, clx_const(cx, hi))), CLX_POST_INT_RANGE, NULL, 0);
  return true;
}

static bool lower_block(ClCx *cx, uint32_t block, uint32_t body) {
  const MirBlockData *data = &cx->func->blocks.ptr[block]; cx->cur = cx->blocks[block]; cl_enter(cx->fb, cx->cur);
  if (cx->cells != NULL) for (uint32_t at = 0; at < cx->npool; at++) cx->pool[at].busy = false;
  for (uint32_t p = 0; p < data->params.len && block != 0; p++) { const MirValue v = data->params.ptr[p].value; if (clx_is_wide(cx, v)) cl_copy(cx->fb, clx_cell(cx, v), cx->cells[v].incoming, cx->cells[v].bytes); }
  for (uint32_t i = 0; i < data->insts.len; i++) {
    const MirInst *inst = &data->insts.ptr[i]; cx->cur_block = block; cx->cur_index = i;
    if (cx->places) set_place(cx, inst->loc, body);
    if (cx->cells != NULL && inst->res != MIR_NONE && cx->cells[inst->res].local) clx_cell_define(cx, inst->res);
    if (!lower_instruction(cx, inst)) return false;
    if (cx->cells != NULL)
      for (uint32_t arg = 0; arg <= inst->nargs; arg++) {
        const MirValue v = arg < inst->nargs ? inst->args[arg] : inst->res;
        if (v == MIR_NONE || !cx->cells[v].wide || !cx->cells[v].local || cx->cells[v].last_use != i) continue;
        for (uint32_t at = 0; at < cx->npool; at++) if (cx->pool[at].slot.id == cx->cells[v].slot.id) cx->pool[at].busy = false;
      }
  }
  cx->cur_block = block; cx->cur_index = (uint32_t)data->insts.len;
  if (cx->places) set_place(cx, data->term_loc, body);
  return lower_terminator(cx, &data->term);
}

bool clx_lower_function(ClCx *cx) {
  const MirFunc *func = cx->func; if (!mir_func_emit_ok(cx->layouts, func, &cx->why)) return false;
  MsArena scratch = {0}; cx->arena = &scratch;
  const uint32_t nvalues = (uint32_t)func->values.len, nblocks = (uint32_t)func->blocks.len;
  uint32_t *first = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, nvalues + 1), total = 0;
  for (uint32_t v = 0; v < nvalues; v++) { first[v] = total; total += (uint32_t)clx_value_leaves(cx, v).len; }
  cx->first = first; clx_plan_cells(cx);
  cx->regs = MS_ARENA_NEW_ARRAY(&scratch, cl_val, total + 1); cx->blocks = MS_ARENA_NEW_ARRAY(&scratch, cl_block, nblocks + 1);
  MirBlock *order = NULL; const uint32_t reachable = mir_rpo(&scratch, func, &order);
  cx->has_result_area = false; clx_frame_areas(cx); cl_fn_begin(cx->fb, cx->mod->funcs[cx->index]);
  const cl_block entry = cx->blocks[0] = cl_entry(cx->fb); uint32_t param_at = 0;
  if (clx_leaves(cx, func->ret).len > 1) { cx->has_result_area = true; cx->result_area = cl_block_param(cx->fb, entry, param_at++); }
  for (uint32_t p = 0; p < func->nparams; p++) {
    const MirValue v = func->blocks.ptr[0].params.ptr[p].value;
    if (clx_is_indirect(cx, func->params[p].ty)) {
      const cl_val addr = cl_block_param(cx->fb, entry, param_at++);
      if (clx_is_wide(cx, v)) { cx->cells[v].addr = addr; cx->cells[v].is_slot = false; cx->cells[v].made = true; } else clx_leaves_at(cx, v, addr, true);
      continue;
    }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, v).len;
    for (uint32_t l = 0; l < leaves; l++) clx_set(cx, v, l, cl_block_param(cx->fb, entry, param_at++));
  }
  if (cx->places) {
    for (size_t i = 0; i < func->names.len; i++) {
      const MirNamedValue *named = &func->names.ptr[i]; uint32_t arg = 0, bits = 0, encoding = 0; const char *type_name = NULL;
      for (uint32_t p = 0; p < func->nparams && arg == 0; p++) arg = func->blocks.ptr[0].params.ptr[p].value == named->value ? p + 1 : 0;
      const MirTy ty = arg == 0 ? MIR_NONE : func->params[arg - 1].ty;
      if (arg == 0 || !named->param || named->scope != 0 || clx_is_indirect(cx, ty) || clx_leaves(cx, ty).len != 1 || !mir_debug_scalar(cx->module, ty, &type_name, &bits, &encoding)) continue;
      const MsSpan name = ms_names_span(&cx->module->names, named->name); char *text = ms_alloc(name.len + 1);
      __builtin_memcpy(text, name.ptr, name.len); text[name.len] = 0;
      cl_var(cx->fb, clx_get(cx, named->value, 0), text, type_name, bits / 8, encoding, 1); ms_free(text);
    }
  }
  for (uint32_t at = 1; at < reachable; at++) {
    const uint32_t blk = order[at]; const MirBlockData *data = &func->blocks.ptr[blk]; cx->blocks[blk] = cl_block_new(cx->fb);
    for (uint32_t idx = 0; idx < data->params.len; idx++) {
      const MirValue param = data->params.ptr[idx].value;
      if (clx_is_wide(cx, param)) { cx->cells[param].incoming = cl_block_param_add(cx->fb, cx->blocks[blk], CL_I64); cx->cells[param].has_incoming = true; }
      else { MsSpan leaves = clx_value_leaves(cx, param); for (uint32_t l = 0; l < leaves.len; l++) clx_set(cx, param, l, cl_block_param_add(cx->fb, cx->blocks[blk], clx_reg_type(leaves.ptr[l]))); }
    }
    if (data->cold) cl_cold(cx->fb, cx->blocks[blk]);
  }
  cx->borrowed = mir_framed_iface_borrows(&scratch, cx->module, func);
  const uint32_t body = mir_func_body_line(func); bool ok = true;
  for (uint32_t at = 0; ok && at < reachable; at++) ok = lower_block(cx, order[at], body);
  if (ok) { cl_seal_all(cx->fb); if (cl_fn_end(cx->fb) != 0) { cx->why = "Cranelift refused the function"; ok = false; } }
  ms_arena_free(&scratch); cx->arena = NULL; cx->borrowed = NULL; cx->cells = NULL; cx->blocks = NULL; cx->regs = NULL; cx->first = NULL;
  ms_free(cx->pool); cx->pool = NULL; cx->npool = cx->cap_pool = 0;
  ms_free(cx->temps); cx->temps = NULL; cx->ntemps = cx->cap_temps = cx->temps_used = 0;
  return ok;
}
