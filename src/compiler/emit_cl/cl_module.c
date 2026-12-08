#include "compiler/emit_cl/cl_emit.h"
#include "compiler/emit_cl/cl_cx.h"

#include <stdlib.h>
#include "base/alloc.h"
#include <string.h>

static const char *clx_c_name(MsStrBuild *text, MsSpan name);
static void clx_define_data(ClModule *mod);
static void clx_free_data(ClModule *mod);
static bool clx_define_tables(ClModule *mod, const MirTableInfo *info, cl_data tables_data, MsStrBuild *why);

/* Owns the module driver: one Cranelift module from one MirModule, its declarations and the C `main`. */



/* A NUL-terminated copy of a name, in `text`. */
static const char *clx_c_name(MsStrBuild *text, MsSpan name) {
  ms_strbuild_clear(text);
  ms_strbuild_append(text, name);
  ms_strbuild_append_byte(text, '\0');
  return (const char *)ms_strbuild_span(text).ptr;
}

static void add_param(cl *cl, cl_sig sig, cl_type type) {
  cl_sig_param(cl, sig, type, type == CL_I8 ? CL_EXT_U : CL_EXT_NONE);
}

/* The signature of a MIR function: a hidden result pointer when the result has several leaves, then the leaves of each
 * argument, or one address for an argument over CLX_DIRECT_BYTES. */
static cl_sig function_sig(ClCx *cx, const MirFunc *func) {
  cl *cl = cx->mod->cl;
  cl_sig sig = cl_sig_new(cl);
  MsSpan result = clx_leaves(cx, func->ret);
  if (result.len > 1) {
    add_param(cl, sig, CL_I64);
  }
  for (uint32_t param = 0; param < func->nparams; param++) {
    if (clx_is_indirect(cx, func->params[param].ty)) {
      add_param(cl, sig, CL_I64);
      continue;
    }
    MsSpan leaves = clx_leaves(cx, func->params[param].ty);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      add_param(cl, sig, clx_reg_type(leaves.ptr[leaf]));
    }
  }
  if (result.len == 1) {
    const cl_type type = clx_reg_type(result.ptr[0]);
    cl_sig_ret(cl, sig, type, type == CL_I8 ? CL_EXT_U : CL_EXT_NONE);
  }
  return sig;
}

/* The signature a runtime function is called with: its scalar leaves, an address for what does not pass directly, a
 * trailing result pointer when the result is not a scalar. */
static cl_sig extern_sig(ClCx *cx, const MirExtern *def) {
  cl *cl = cx->mod->cl;
  cl_sig c_sig;
  if (clx_c_sig(cx, def, &c_sig)) {
    return c_sig;
  }
  const bool is_c = !ms_span_starts_with_text(ms_names_span(&cx->module->names, def->name), "msrt_") &&
                    !ms_span_starts_with_text(ms_names_span(&cx->module->names, def->name), "msstd_");
  cl_sig sig = cl_sig_new(cl);
  const uint32_t declared = def->variadic ? def->nfixed : def->nparams; /* a variadic call brings its own signature */
  for (uint32_t param = def->indirect ? 1 : 0; param < declared; param++) { /* a `CFn` call's callee is no parameter */
    const MirTy type = def->params[param].ty;
    if (type == MIR_PTR || !mir_rt_direct(cx->module, cx->layouts, type)) {
      add_param(cl, sig, CL_I64);
      continue;
    }
    MsSpan leaves = clx_leaves(cx, type);
    if (def->c_abi && leaves.len == 1) {
      clx_c_scalar_param(cl, sig, leaves.ptr[0]);
      continue;
    }
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      cl_type t = clx_reg_type(leaves.ptr[leaf]);
      if (leaves.ptr[leaf] == MIR_LEAF_F32 && is_c) {
        t = CL_F32;
      }
      add_param(cl, sig, t);
    }
  }
  MsSpan result = clx_leaves(cx, def->ret);
  const bool direct = mir_rt_direct(cx->module, cx->layouts, def->ret);
  const bool option = direct && mir_ty_data(cx->module, def->ret)->kind == MK_OPT && result.len == 2;
  if (!direct || option) {
    add_param(cl, sig, CL_I64);
  }
  if (option) {
    cl_sig_ret(cl, sig, CL_I8, CL_EXT_U);
  } else if (direct && result.len == 1) {
    const cl_type type = clx_rt_leaf_type(result.ptr[0], is_c);
    cl_sig_ret(cl, sig, type, !def->c_abi && type == CL_I8 ? CL_EXT_U : CL_EXT_NONE);
  }
  return sig;
}

cl_sig clx_extern_signature(ClCx *cx, const MirExtern *def) {
  return extern_sig(cx, def);
}

/* ---- runtime functions, declared on first use ---- */

/* A scratch context that only answers questions about types: the module-level lookups run outside any function. */
static ClCx scratch_cx(ClModule *mod) {
  ClCx cx = {0};
  cx.mod = mod;
  cx.module = mod->module;
  cx.layouts = mod->layouts;
  return cx;
}

cl_func clx_extern_func(ClModule *mod, uint32_t external) {
  if (mod->extern_made[external]) {
    return mod->externs[external];
  }
  const MirModule *module = mod->module;
  /* The module keeps one entry per signature, so a name may be listed twice: one declaration serves both.
   * In multi-CGU mode, deduplicate only against this CGU's referenced externs (matching emit.c) so
   * unrelated files never alter this CGU's declared signature. */
  if (mod->multi) {
    for (uint32_t i = 0; i < mod->cgu->nref_externs; i++) {
      const uint32_t candidate = mod->cgu->ref_externs[i];
      if (candidate == external) {
        break;
      }
      if (module->externs.ptr[candidate].name == module->externs.ptr[external].name) {
        mod->externs[external] = clx_extern_func(mod, candidate);
        mod->extern_made[external] = true;
        return mod->externs[external];
      }
    }
  } else {
    for (uint32_t earlier = 0; earlier < external; earlier++) {
      if (module->externs.ptr[earlier].name == module->externs.ptr[external].name) {
        mod->externs[external] = clx_extern_func(mod, earlier);
        mod->extern_made[external] = true;
        return mod->externs[external];
      }
    }
  }
  ClCx cx = scratch_cx(mod);
  const MirExtern *def = &module->externs.ptr[external];
  MsStrBuild text = ms_strbuild_new();
  const char *name = clx_c_name(&text, ms_names_span(&module->names, def->name));
  mod->externs[external] = cl_declare_func(mod->cl, name, extern_sig(&cx, def), CL_IMPORT);
  mod->extern_made[external] = true;
  ms_strbuild_free(&text);
  return mod->externs[external];
}

static void cache_named(ClModule *mod, const char *name, cl_func func) {
  if (mod->nnamed == mod->cap_named) {
    mod->cap_named = mod->cap_named == 0 ? 32 : mod->cap_named * 2;
    mod->named = ms_realloc(mod->named, mod->cap_named * sizeof *mod->named);
  }
  mod->named[mod->nnamed++] = (struct ClNamed){name, func};
}

cl_func clx_runtime_func(ClModule *mod, const char *name, uint32_t nargs, bool has_result) {
  for (uint32_t index = 0; index < mod->nnamed; index++) {
    if (mod->named[index].name == name) {
      return mod->named[index].func;
    }
  }
  const MirModule *module = mod->module;
  const MsSpan wanted = ms_span_of_text(name);
  if (mod->multi) {
    for (uint32_t i = 0; i < mod->cgu->nref_externs; i++) {
      const uint32_t index = mod->cgu->ref_externs[i];
      if (ms_span_equal(ms_names_span(&module->names, module->externs.ptr[index].name), wanted)) {
        const cl_func func = clx_extern_func(mod, index);
        cache_named(mod, name, func);
        return func;
      }
    }
  } else {
    for (uint32_t index = 0; index < module->externs.len; index++) {
      if (ms_span_equal(ms_names_span(&module->names, module->externs.ptr[index].name), wanted)) {
        const cl_func func = clx_extern_func(mod, index);
        cache_named(mod, name, func);
        return func;
      }
    }
  }
  cl_sig sig = cl_sig_new(mod->cl);
  for (uint32_t arg = 0; arg < nargs; arg++) {
    cl_sig_param(mod->cl, sig, CL_I64, CL_EXT_NONE);
  }
  if (has_result) {
    cl_sig_ret(mod->cl, sig, CL_I64, CL_EXT_NONE);
  }
  const cl_func func = cl_declare_func(mod->cl, name, sig, CL_IMPORT);
  cache_named(mod, name, func);
  return func;
}

cl_func clx_post_func(ClModule *mod, ClPost post) {
  static const struct {
    const char *name;
    uint32_t nargs;
  } posts[CLX_POST_COUNT] = {
      [CLX_POST_INT_OVERFLOW] = {"msrt_post_int_overflow", 0}, [CLX_POST_INT_RANGE] = {"msrt_post_int_range", 0},
      [CLX_POST_DIV_ZERO] = {"msrt_post_div_zero", 0},         [CLX_POST_REM_ZERO] = {"msrt_post_rem_zero", 0},
      [CLX_POST_INDEX] = {"msrt_post_index", 2},               [CLX_POST_FAULT_POSTED] = {"msrt_fault_posted", 0},
  };
  return clx_runtime_func(mod, posts[post].name, posts[post].nargs, false);
}

/* ---- the C `main` ---- */

/* `int main(int argc, char **argv)`: hands the entry function and the tables to the runtime (`msrt_start`). */
static void define_main(ClModule *mod, cl_fn *fb, const cl_data *tables) {
  cl *cl = mod->cl;
  cl_sig main_sig = cl_sig_new(cl);
  cl_sig_param(cl, main_sig, CL_I32, CL_EXT_NONE);
  cl_sig_param(cl, main_sig, CL_I64, CL_EXT_NONE);
  cl_sig_ret(cl, main_sig, CL_I32, CL_EXT_NONE);
  cl_sig start_sig = cl_sig_new(cl);
  cl_sig_param(cl, start_sig, CL_I64, CL_EXT_NONE);
  cl_sig_param(cl, start_sig, CL_I64, CL_EXT_NONE);
  cl_sig_param(cl, start_sig, CL_I32, CL_EXT_NONE);
  cl_sig_param(cl, start_sig, CL_I64, CL_EXT_NONE);
  cl_sig_ret(cl, start_sig, CL_I32, CL_EXT_NONE);
  const cl_func main_func = cl_declare_func(cl, "main", main_sig, CL_EXPORT);
  const cl_func start = cl_declare_func(cl, "msrt_start", start_sig, CL_IMPORT);
  cl_fn_begin(fb, main_func);
  const cl_block entry = cl_entry(fb);
  cl_val entry_address = cl_func_addr(fb, mod->funcs[mod->module->entry]);
  cl_val tables_address = tables != NULL ? cl_data_addr(fb, *tables) : cl_i64const(fb, 0);
  cl_val result = cl_call1(fb, start,
                                 (cl_val[]){entry_address, tables_address, cl_block_param(fb, entry, 0),
                                               cl_block_param(fb, entry, 1)}, 4);
  cl_ret1(fb, result);
  cl_seal_all(fb);
  cl_fn_end(fb);
}

/* ---- the module ---- */

bool clx_emit_cgu(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi,
                  const ClOptions *options, MsStrBuild *object, MsStrBuild *why) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  ClModule mod = {0};
  mod.module = module;
  mod.data = data;
  mod.cgu = cgu;
  mod.multi = multi;
  mod.per_file = options->per_file;
  mod.layouts = &layouts;
  /* When compiling many CGUs in parallel, each CGU uses 1 Cranelift thread to avoid oversubscription;
   * single-unit builds honor `MS_CL_THREADS` or Cranelift's core-count default. */
  const char *threads = multi ? "1" : getenv("MS_CL_THREADS");
  const char *const keys[] = {"opt_level", "threads"};
  const char *vals[] = {"speed", threads};
  mod.cl = cl_new(NULL, threads != NULL ? 2 : 1, keys, vals);
  if (mod.cl == NULL) {
    ms_strbuild_append_text(why, "Cranelift: ");
    ms_strbuild_append_text(why, cl_error(NULL));
    mir_layouts_free(&layouts);
    return false;
  }
  const uint32_t total_funcs = (uint32_t)module->funcs.len;
  const uint32_t nfuncs = cgu->nfuncs;
  mod.funcs = ms_alloc_zeroed((total_funcs + 1) * sizeof(cl_func));
  mod.externs = ms_alloc_zeroed((module->externs.len + 1) * sizeof(cl_func));
  mod.extern_made = ms_alloc_zeroed(module->externs.len + 1);
  uint32_t *scope_base = ms_alloc((nfuncs + 1) * sizeof(uint32_t));
  uint32_t total_scopes = 0;
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li];
    scope_base[li] = total_scopes;
    total_scopes += (uint32_t)module->funcs.ptr[gfi].scopes.len;
  }
  ClCx cx = scratch_cx(&mod);
  MsStrBuild text = ms_strbuild_new();
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li];
    const MirFunc *func = &module->funcs.ptr[gfi];
    const bool exported =
        options->per_file ? (func->linkage == ML_EXPORT || module->entry == gfi)
                          : (multi || options->export_all || func->linkage == ML_EXPORT || module->entry == gfi);
    cx.func = func;
    mod.funcs[gfi] = cl_declare_func(mod.cl, clx_c_name(&text, ms_names_span(&module->names, func->name)),
                                     function_sig(&cx, func), exported ? CL_EXPORT : CL_LOCAL);
    if (options->places) {
      const MsSpan shown = ms_names_span(&module->names, func->display != MS_NAME_EMPTY ? func->display : func->name);
      cl_func_name(mod.cl, mod.funcs[gfi], clx_c_name(&text, shown));
    }
  }
  for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
    const uint32_t gfi = cgu->ref_funcs[ri];
    const MirFunc *func = &module->funcs.ptr[gfi];
    cx.func = func;
    mod.funcs[gfi] = cl_declare_func(mod.cl, clx_c_name(&text, ms_names_span(&module->names, func->name)),
                                     function_sig(&cx, func), CL_IMPORT);
  }
  clx_define_data(&mod);
  if (options->places) {
    for (uint32_t file = 0; file < cgu->nfiles; file++) {
      cl_dwarf_file(mod.cl, file, clx_c_name(&text, cgu->files[file]));
    }
  }
  const MirTableInfo *table_info = options->tables != NULL ? &cgu->tables : NULL;
  cl_data tables_data = {0};
  cl_data main_tables = {0};
  const bool emit_tables = table_info != NULL;
  if (emit_tables) {
    tables_data = cl_declare_data(mod.cl, clx_c_name(&text, cgu->table_symbol), CL_EXPORT, 0, 0);
    if (multi && cgu->defines_main) {
      main_tables = cl_declare_data(mod.cl, "ms_tables", CL_IMPORT, 0, 0);
    } else {
      main_tables = tables_data;
    }
  }
  bool ok = true;
  cl_fn *fb = cl_fn_new(mod.cl);
  cx.fb = fb;
  cx.places = options->places;
  cx.wide_leaves = options->wide_leaves;
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li];
    cx.func = &module->funcs.ptr[gfi];
    cx.index = gfi;
    cx.why = NULL;
    cx.scope_base = scope_base[li];
    cx.body_scope = total_scopes + li + 1;
    if (clx_lower_function(&cx)) {
      continue;
    }
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name));
    ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : cl_fn_error(fb));
    ok = false;
  }
  if (ok && cgu->defines_main && module->entry != MIR_NONE) {
    define_main(&mod, fb, emit_tables ? &main_tables : NULL);
  }
  cl_fn_free(fb);
  if (ok && emit_tables) {
    ok = clx_define_tables(&mod, table_info, tables_data, why);
  }
  if (ok) {
    size_t size = 0;
    const uint8_t *bytes = cl_finish(mod.cl, &size);
    if (bytes == NULL) {
      ms_strbuild_printf(why, "Cranelift: %s\n", cl_error(mod.cl));
      ok = false;
    } else {
      ms_strbuild_append(object, ms_span_of(bytes, size));
    }
  }
  clx_free_data(&mod);
  cl_free(mod.cl);
  ms_strbuild_free(&text);
  ms_free(scope_base);
  ms_free(mod.funcs);
  ms_free(mod.externs);
  ms_free(mod.extern_made);
  ms_free(mod.named);
  mir_layouts_free(&layouts);
  return ok;
}

enum { CL_TABLES_SET_VERSION = 4 };

bool clx_emit_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *object, MsStrBuild *why) {
  const char *const keys[] = {"opt_level", "threads"};
  const char *const vals[] = {"none", "1"};
  cl *c = cl_new(NULL, 2, keys, vals);
  if (c == NULL) {
    ms_strbuild_append_text(why, "Cranelift: ");
    ms_strbuild_append_text(why, cl_error(NULL));
    return false;
  }
  MsStrBuild text = ms_strbuild_new();
  const cl_data set_sym = cl_declare_data(c, "ms_tables", CL_EXPORT, 0, 0);
  const uint32_t blob_size = 8u + count * 8u;
  uint8_t *blob = ms_alloc_zeroed(blob_size);
  for (unsigned i = 0; i < 4; i++) {
    blob[i] = (uint8_t)((uint32_t)CL_TABLES_SET_VERSION >> (8 * i));
    blob[4 + i] = (uint8_t)(count >> (8 * i));
  }
  cl_reloc *relocs = ms_alloc((count + 1) * sizeof *relocs);
  for (uint32_t i = 0; i < count; i++) {
    const cl_data item = cl_declare_data(c, clx_c_name(&text, table_symbols[i]), CL_IMPORT, 0, 0);
    relocs[i] = (cl_reloc){.offset = 8u + i * 8u, .kind = 1, .target = item.id, .addend = 0};
  }
  cl_define_data(c, set_sym, blob, blob_size, 8, relocs, count);
  size_t size = 0;
  const uint8_t *bytes = cl_finish(c, &size);
  bool ok = bytes != NULL;
  if (!ok) {
    ms_strbuild_printf(why, "Cranelift: %s\n", cl_error(c));
  } else {
    ms_strbuild_append(object, ms_span_of(bytes, size));
  }
  ms_free(relocs);
  ms_free(blob);
  ms_strbuild_free(&text);
  cl_free(c);
  return ok;
}

/* Owns static data: the symbols MIR decided on (descriptors, vtables, globals, long literals), defined in the object,
 * and the operations that name them. */



/* The runtime's data symbol `name`, declared on first use. */
static cl_data runtime_data(ClModule *mod, MsSpan name) {
  for (uint32_t index = 0; index < mod->nruntime; index++) {
    if (ms_span_equal(mod->runtime[index].name, name)) {
      return mod->runtime[index].data;
    }
  }
  if (mod->nruntime == mod->cap_runtime) {
    mod->cap_runtime = mod->cap_runtime == 0 ? 16 : mod->cap_runtime * 2;
    mod->runtime = ms_realloc(mod->runtime, mod->cap_runtime * sizeof *mod->runtime);
  }
  MsStrBuild text = ms_strbuild_new();
  const cl_data data = cl_declare_data(mod->cl, clx_c_name(&text, name), CL_IMPORT, 1, 0);
  ms_strbuild_free(&text);
  mod->runtime[mod->nruntime++] = (struct ClRuntimeData){name, data};
  return data;
}

static cl_reloc reloc_of(ClModule *mod, const MirReloc *reloc) {
  switch (reloc->to.kind) {
  case MREF_DATA:
    return (cl_reloc){.offset = reloc->offset, .kind = 1, .target = mod->syms[reloc->to.index].id};
  case MREF_FUNC:
    return (cl_reloc){.offset = reloc->offset, .kind = 0, .target = mod->funcs[reloc->to.index].id};
  default:
    return (cl_reloc){.offset = reloc->offset, .kind = 1, .target = runtime_data(mod, reloc->to.runtime).id};
  }
}

static void clx_define_data(ClModule *mod) {
  const MirData *data = mod->data;
  const MirCgu *cgu = mod->cgu;
  MsStrBuild text = ms_strbuild_new();
  mod->syms = ms_alloc_zeroed((data->syms.len + 1) * sizeof(cl_data));
  if (!cgu->defines_data) {
    for (uint32_t i = 0; i < cgu->nref_data; i++) {
      const uint32_t index = cgu->ref_data[i];
      const MirDataSym *sym = &data->syms.ptr[index];
      mod->syms[index] = cl_declare_data(mod->cl, clx_c_name(&text, sym->name), CL_IMPORT, sym->writable ? 1 : 0, 0);
    }
    ms_strbuild_free(&text);
    return;
  }
  const cl_linkage linkage = mod->per_file ? CL_LOCAL : (mod->multi ? CL_EXPORT : CL_LOCAL);
  for (uint32_t index = 0; index < data->syms.len; index++) {
    const MirDataSym *sym = &data->syms.ptr[index];
    mod->syms[index] = cl_declare_data(mod->cl, clx_c_name(&text, sym->name), linkage, sym->writable ? 1 : 0, 0);
  }
  for (uint32_t index = 0; index < data->syms.len; index++) {
    const MirDataSym *sym = &data->syms.ptr[index];
    cl_reloc *relocs = ms_alloc((sym->nrelocs + 1) * sizeof(cl_reloc));
    for (uint32_t at = 0; at < sym->nrelocs; at++) {
      relocs[at] = reloc_of(mod, &sym->relocs[at]);
    }
    uint8_t *bytes = NULL;
    if (sym->bytes.len != 0) {
      bytes = ms_alloc_zeroed(sym->size > sym->bytes.len ? sym->size : sym->bytes.len);
      memcpy(bytes, sym->bytes.ptr, sym->bytes.len);
    }
    cl_define_data(mod->cl, mod->syms[index], bytes, sym->size, sym->align, relocs, sym->nrelocs);
    ms_free(bytes);
    ms_free(relocs);
  }
  ms_strbuild_free(&text);
}

static void clx_free_data(ClModule *mod) {
  ms_free(mod->syms);
  ms_free(mod->runtime);
  mod->syms = NULL;
  mod->runtime = NULL;
}

static cl_val clx_ref_address(ClCx *cx, MirRef ref) {
  switch (ref.kind) {
  case MREF_DATA:
    return cl_data_addr(cx->fb, cx->mod->syms[ref.index]);
  case MREF_FUNC:
    return cl_func_addr(cx->fb, cx->mod->funcs[ref.index]);
  default:
    return cl_data_addr(cx->fb, runtime_data(cx->mod, ref.runtime));
  }
}

static bool typedesc(ClCx *cx, const MirInst *inst) {
  const MirRef ref = mir_data_desc(cx->mod->data, (MirTy)inst->imm.a);
  if (ref.kind == MREF_RUNTIME && ref.runtime.len == 0) {
    cx->why = "typedesc of a type the data table did not see";
    return false;
  }
  clx_set(cx, inst->res, 0, clx_ref_address(cx, ref));
  return true;
}

static bool shape_table(ClCx *cx, const MirInst *inst) {
  const MirRef ref = mir_data_shape(cx->mod->data, (MirTy)inst->imm.a);
  if (ref.kind == MREF_RUNTIME) {
    cx->why = "shape of a type the data table did not see";
    return false;
  }
  clx_set(cx, inst->res, 0, clx_ref_address(cx, ref));
  return true;
}

/* `str`: a short literal is two constant words; a long one is the address of its bytes and a tag. */
static bool string_literal(ClCx *cx, const MirInst *inst) {
  bool is_static = false;
  uint64_t lo = 0;
  uint64_t hi = 0;
  const uint32_t id = inst->imm.a;
  mir_str_lit_words(ms_names_span(&cx->module->strings, id), &is_static, &lo, &hi);
  if (!is_static) {
    clx_set(cx, inst->res, 0, clx_const(cx, (int64_t)lo));
  } else if (cx->mod->data->strings.ptr[id] == MIR_NONE) {
    cx->why = "str without static data";
    return false;
  } else {
    clx_set(cx, inst->res, 0, cl_data_addr(cx->fb, cx->mod->syms[cx->mod->data->strings.ptr[id]]));
  }
  clx_set(cx, inst->res, 1, clx_const(cx, (int64_t)hi));
  return true;
}

bool clx_data_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_TypeDesc:
    return typedesc(cx, inst);
  case MOP_Shape:
    return shape_table(cx, inst);
  case MOP_StrLit:
    return string_literal(cx, inst);
  default:
    *handled = false;
    return true;
  }
}

/* Owns the fault tables: the symbol and line tables the runtime reads to name functions and source lines in a trace
 * (`ms_tables`, built by mir_fault_tables). The library reports each function's code size and the source place of
 * every range of its code; the addresses in the table are relocations against the functions. */


static bool clx_define_tables(ClModule *mod, const MirTableInfo *info, cl_data tables_data, MsStrBuild *why) {
  const MirModule *module = mod->module;
  const MirCgu *cgu = mod->cgu;
  const uint32_t nfuncs = cgu->nfuncs;
  if (cl_wait(mod->cl) != 0) {
    ms_strbuild_printf(why, "Cranelift: %s\n", cl_error(mod->cl));
    return false;
  }
  MsArena arena = ms_arena_new();
  MirFuncTable *funcs = MS_ARENA_NEW_ARRAY(&arena, MirFuncTable, (size_t)nfuncs + 1);
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li];
    const MirFunc *func = &module->funcs.ptr[gfi];
    uint64_t offset = 0;
    uint32_t size = 0;
    uint32_t count = 0;
    cl_func_info(mod->cl, mod->funcs[gfi], &offset, &size);
    const cl_code_range *found = cl_func_ranges(mod->cl, mod->funcs[gfi], &count);
    MirCodeRange *ranges = MS_ARENA_NEW_ARRAY(&arena, MirCodeRange, (size_t)count + 1);
    const uint32_t body_scope = info->nscopes - nfuncs + li + 1;
    const uint32_t fn_file = func->loc.file < module->files.len ? cgu->file_map[func->loc.file] : func->loc.file;
    for (uint32_t at = 0; at < count; at++) {
      const bool known = found[at].file != UINT32_MAX;
      const uint32_t scope = known && found[at].column != body_scope ? found[at].column : 0;
      ranges[at] = (MirCodeRange){.off = found[at].off,
                                  .file = known ? found[at].file : fn_file,
                                  .line = known ? found[at].line : func->loc.line,
                                  .scope = scope};
    }
    funcs[li] = (MirFuncTable){.name = info->display[li], .file = fn_file, .line = func->loc.line,
                               .size = size, .ranges = ranges, .nranges = count};
  }
  MirTables tables;
  mir_fault_tables_files(&arena, module, cgu->files, cgu->nfiles, funcs, nfuncs, info->scopes, info->nscopes, &tables);
  cl_reloc *relocs = ms_alloc((MIR_TABLE_POINTERS + tables.npcs + 1) * sizeof(cl_reloc));
  uint32_t nrelocs = 0;
  for (uint32_t at = 0; at < MIR_TABLE_POINTERS; at++) {
    relocs[nrelocs++] = (cl_reloc){.offset = (uint32_t)tables.pointers[at].at, .kind = 1, .target = tables_data.id,
                                   .addend = (int64_t)tables.pointers[at].to};
  }
  for (size_t at = 0; at < tables.npcs; at++) {
    const uint32_t gfi = cgu->funcs[tables.pcs[at].func];
    relocs[nrelocs++] = (cl_reloc){.offset = (uint32_t)tables.pcs[at].at, .kind = 0,
                                   .target = mod->funcs[gfi].id, .addend = (int64_t)tables.pcs[at].off};
  }
  cl_define_data(mod->cl, tables_data, tables.blob, (uint32_t)tables.size, 8, relocs, nrelocs);
  ms_free(relocs);
  ms_arena_free(&arena);
  return true;
}
