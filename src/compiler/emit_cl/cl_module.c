/* Owns the module driver: one Cranelift module from one MirModule, its declarations and the C `main`. */
#include "compiler/emit_cl/cl_emit.h"

#include <stdlib.h>

#include "base/alloc.h"
#include "compiler/emit_cl/cl_func.h"

/* A NUL-terminated copy of a name, in `text`. */
const char *clx_c_name(MsStrBuild *text, MsSpan name) {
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
   * In multi-CGU mode, deduplicate only against this CGU's referenced externs (matching emit_decl.c) so
   * unrelated files never alter this CGU's declared signature. */
  if (mod->cgu != NULL && mod->multi) {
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
  if (mod->cgu != NULL && mod->multi) {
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
      [CLX_POST_DIV_OVERFLOW] = {"msrt_post_div_overflow", 2}, [CLX_POST_INDEX] = {"msrt_post_index", 2},
      [CLX_POST_FAULT_POSTED] = {"msrt_fault_posted", 0},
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

static bool emit_cl_unit(const MirModule *module, const MirData *data, const MirGlue *glue, const MirCgu *cgu,
                         bool multi, const ClOptions *options, MsStrBuild *object, MsStrBuild *why) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  ClModule mod = {0};
  mod.module = module;
  mod.data = data;
  mod.glue = glue;
  mod.cgu = cgu;
  mod.multi = multi;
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
  const uint32_t nfuncs = cgu != NULL ? cgu->nfuncs : total_funcs;
  mod.funcs = ms_alloc_zeroed((total_funcs + 1) * sizeof(cl_func));
  mod.externs = ms_alloc_zeroed((module->externs.len + 1) * sizeof(cl_func));
  mod.extern_made = ms_alloc_zeroed(module->externs.len + 1);
  uint32_t *scope_base = ms_alloc((nfuncs + 1) * sizeof(uint32_t));
  uint32_t total_scopes = 0;
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu != NULL ? cgu->funcs[li] : li;
    scope_base[li] = total_scopes;
    total_scopes += (uint32_t)module->funcs.ptr[gfi].scopes.len;
  }
  ClCx cx = scratch_cx(&mod);
  MsStrBuild text = ms_strbuild_new();
  for (uint32_t li = 0; li < nfuncs; li++) {
    const uint32_t gfi = cgu != NULL ? cgu->funcs[li] : li;
    const MirFunc *func = &module->funcs.ptr[gfi];
    const bool exported = multi || options->export_all || func->linkage == ML_EXPORT || module->entry == gfi;
    cx.func = func;
    mod.funcs[gfi] = cl_declare_func(mod.cl, clx_c_name(&text, ms_names_span(&module->names, func->name)),
                                     function_sig(&cx, func), exported ? CL_EXPORT : CL_LOCAL);
    if (options->places) {
      const MsSpan shown = ms_names_span(&module->names, func->display != MS_NAME_EMPTY ? func->display : func->name);
      cl_func_name(mod.cl, mod.funcs[gfi], clx_c_name(&text, shown));
    }
  }
  if (cgu != NULL) {
    for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
      const uint32_t gfi = cgu->ref_funcs[ri];
      const MirFunc *func = &module->funcs.ptr[gfi];
      cx.func = func;
      mod.funcs[gfi] = cl_declare_func(mod.cl, clx_c_name(&text, ms_names_span(&module->names, func->name)),
                                       function_sig(&cx, func), CL_IMPORT);
    }
  }
  clx_define_data(&mod);
  if (options->places) {
    const MsSpan *files = cgu != NULL ? cgu->files : module->files.ptr;
    const uint32_t nfiles = cgu != NULL ? cgu->nfiles : (uint32_t)module->files.len;
    for (uint32_t file = 0; file < nfiles; file++) {
      cl_dwarf_file(mod.cl, file, clx_c_name(&text, files[file]));
    }
  }
  const MirTableInfo *table_info = (cgu != NULL && options->tables != NULL) ? &cgu->tables : options->tables;
  cl_data tables_data = {0};
  cl_data main_tables = {0};
  const bool emit_tables = table_info != NULL;
  if (emit_tables) {
    const MsSpan tsym = cgu != NULL ? cgu->table_symbol : ms_span_of_text("ms_tables");
    tables_data = cl_declare_data(mod.cl, clx_c_name(&text, tsym), CL_EXPORT, 0, 0);
    if (multi && (cgu == NULL || cgu->defines_main)) {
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
    const uint32_t gfi = cgu != NULL ? cgu->funcs[li] : li;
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
  const bool emit_main = cgu != NULL ? cgu->defines_main : (module->entry != MIR_NONE);
  if (ok && emit_main && module->entry != MIR_NONE) {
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

bool clx_emit_module(const MirModule *module, const MirData *data, const MirGlue *glue, const ClOptions *options,
                     MsStrBuild *object, MsStrBuild *why) {
  return emit_cl_unit(module, data, glue, NULL, false, options, object, why);
}

bool clx_emit_cgu(const MirModule *module, const MirData *data, const MirGlue *glue, const MirCgu *cgu, bool multi,
                  const ClOptions *options, MsStrBuild *object, MsStrBuild *why) {
  return emit_cl_unit(module, data, glue, cgu, multi, options, object, why);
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
