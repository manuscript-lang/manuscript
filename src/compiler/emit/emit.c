/* Owns the module driver: one LLVM module from one MirModule. */
#include "compiler/emit/emit.h"

#include "compiler/emit/emit_debug.h"
#include "compiler/emit/emit_decl.h"
#include "compiler/emit/emit_hints.h"
#include "compiler/emit/emit_func.h"
#include "compiler/emit/emit_units.h"

#include "base/alloc.h"

/* The LLVM target triple of the machine the emitter runs on, which is the one the program is built for.
 * Without it a tool that reads the IR alone (`opt`) assumes a generic layout and sizes loops differently from
 * the compiler. Windows executables link over the mingw-w64 CRT. */
#if defined(__x86_64__) || defined(_M_X64)
#define EMIT_ARCH "x86_64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define EMIT_ARCH "aarch64"
#endif

#if defined(EMIT_ARCH) && defined(__linux__)
#define EMIT_TRIPLE EMIT_ARCH "-unknown-linux-gnu"
#elif defined(EMIT_ARCH) && defined(__APPLE__)
#define EMIT_TRIPLE EMIT_ARCH "-apple-darwin"
#elif defined(EMIT_ARCH) && defined(_WIN32)
#define EMIT_TRIPLE EMIT_ARCH "-w64-windows-gnu"
#endif

/* The metadata the list element accesses refer to: a root, the scalar element type and its access tag. */
#define EMIT_TBAA_ROOT 900000
#define EMIT_TBAA_SCALAR 900001
#define EMIT_TBAA_SCALAR_TAG 900002
#define EMIT_TBAA_HEADER 900003
#define EMIT_TBAA_HEADER_TAG 900004

static void write_tbaa(MsStrBuild *out) {
  ms_strbuild_printf(out,
                     "!%d = !{!\"ms.tbaa\"}\n!%d = !{!\"ms.scalar-elem\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n"
                     "!%d = !{!\"ms.list-header\", !%d, i64 0}\n!%d = !{!%d, !%d, i64 0}\n!%d = !{}\n",
                     EMIT_TBAA_ROOT, EMIT_TBAA_SCALAR, EMIT_TBAA_ROOT, EMIT_TBAA_SCALAR_TAG, EMIT_TBAA_SCALAR,
                     EMIT_TBAA_SCALAR, EMIT_TBAA_HEADER, EMIT_TBAA_ROOT, EMIT_TBAA_HEADER_TAG, EMIT_TBAA_HEADER,
                     EMIT_TBAA_HEADER, EMIT_METADATA_EMPTY);
  ms_strbuild_printf(out, "!%d = !{!\"branch_weights\", i32 1, i32 64}\n!%d = !{!\"branch_weights\", i32 64, i32 1}\n",
                     EMIT_PROF_FIRST_COLD, EMIT_PROF_SECOND_COLD);
}

/* The file name the compile unit shows: the base name of the first function's file. */
static MsSpan source_name(const MirModule *module) {
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    uint32_t file = module->funcs.ptr[index].loc.file;
    if (file >= module->files.len) {
      continue;
    }
    MsSpan name = module->files.ptr[file];
    for (size_t at = name.len; at > 0; at--) {
      if (name.ptr[at - 1] == '/' || name.ptr[at - 1] == '\\') {
        return ms_span_of(name.ptr + at, name.len - at);
      }
    }
    return name;
  }
  return ms_span_of_text("ms");
}

bool emit_host_windows(void) {
#ifdef _WIN32
  return true;
#else
  return false;
#endif
}

MsSpan emit_host_triple(void) {
#ifdef EMIT_TRIPLE
  return ms_span_of_text(EMIT_TRIPLE);
#else
  return ms_span_of(NULL, 0);
#endif
}

/* The data, declarations and metadata every module ends with; only module 0 defines the data. */
static void write_tail(EmitCx *cx, const EmitOptions *options, uint32_t unit) {
  emit_define_data(cx, unit == 0);
  emit_declarations(cx);
  write_tbaa(cx->out);
  if (options->places) {
    emit_debug_finish(cx, source_name(cx->module));
  }
}

bool emit_module(const MirModule *module, const MirData *data, const MirGlue *glue, const EmitOptions *options,
                 MsStrBuild *out, uint32_t *units, MsStrBuild *why) {
#ifdef EMIT_TRIPLE
  ms_strbuild_printf(out, "target triple = \"%s\"\n", EMIT_TRIPLE);
#endif
  const size_t first = ms_strbuild_length(out);
  EmitFuncSpan *spans = ms_alloc(sizeof(EmitFuncSpan) * (module->funcs.len + 1));
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {0};
  cx.module = module;
  cx.out = out;
  cx.layouts = &layouts;
  cx.data = data;
  cx.glue = glue;
  cx.wide_leaves = options->wide_leaves;
  cx.wide_hide = options->wide_hide;
  cx.poison_slots = options->poison_slots;
  EmitDebug debug;
  uint32_t total_scopes = 0;
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    total_scopes += (uint32_t)module->funcs.ptr[index].scopes.len;
  }
  if (options->places) {
    emit_debug_init(&debug);
    cx.debug = &debug;
  }
  EmitHints hints;
  emit_hints_init(&hints, module);
  uint32_t scope_base = 0;
  bool ok = true;
  for (uint32_t index = 0; index < module->funcs.len; index++) {
    cx.func = &module->funcs.ptr[index];
    cx.why = NULL;
    cx.next = 0;
    cx.body_line = 0;
    cx.scope_base = scope_base;
    cx.body_scope = total_scopes + index + 1;
    cx.pure = emit_hint_pure(&cx, &hints, index);
    scope_base += (uint32_t)cx.func->scopes.len;
    spans[index].from = ms_strbuild_length(out);
    spans[index].to = spans[index].from;
    if (emit_function(&cx, index)) {
      spans[index].to = ms_strbuild_length(out);
      continue;
    }
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name));
    ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : "unsupported");
    ok = false;
  }
  emit_hints_free(&hints);
  cx.func = NULL;
  *units = ok ? emit_unit_count(options, ms_strbuild_length(out) - first) : 1;
  if (*units > 1) {
    MsStrBuild whole = *out;
    MsStrBuild parts[EMIT_MAX_UNITS];
    for (uint32_t unit = 0; unit < *units; unit++) {
      parts[unit] = ms_strbuild_new();
    }
    *units = emit_split_functions(ms_strbuild_span(&whole), first, spans, (uint32_t)module->funcs.len, *units, parts);
    ms_strbuild_free(&whole);
    *out = parts[0];
    for (uint32_t unit = 1; unit < *units; unit++) {
      out[unit] = parts[unit];
    }
  }
  for (uint32_t unit = 0; unit < *units; unit++) {
    cx.out = &out[unit];
    write_tail(&cx, options, unit);
  }
  mir_layouts_free(&layouts);
  if (options->places) {
    emit_debug_free(&debug);
  }
  ms_free(spans);
  return ok;
}

/* ~128 KiB of LLVM function IR corresponds to roughly 900 MIR instructions. */
enum { SPLIT_MIR_INST_THRESHOLD = 900 };

bool emit_should_split_llvm(const MirModule *module, const EmitOptions *options) {
  if (options->units == 1) {
    return false;
  }
  if (options->units >= 2 && options->unit_bytes == 0) {
    return true;
  }
  size_t insts = 0;
  for (size_t fi = 0; fi < module->funcs.len; fi++) {
    const MirFunc *fn = &module->funcs.ptr[fi];
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      insts += fn->blocks.ptr[bi].insts.len;
      if (insts >= SPLIT_MIR_INST_THRESHOLD) {
        return true;
      }
    }
  }
  return false;
}

static MsSpan cgu_source_name(const MirCgu *cgu) {
  if (cgu->nfiles > 0) {
    const MsSpan name = cgu->files[0];
    for (size_t at = name.len; at > 0; at--) {
      if (name.ptr[at - 1] == '/' || name.ptr[at - 1] == '\\') {
        return ms_span_of(name.ptr + at, name.len - at);
      }
    }
    return name;
  }
  return cgu->tag.len > 0 ? cgu->tag : ms_span_of_text("ms");
}

bool emit_cgu(const MirModule *module, const MirData *data, const MirGlue *glue, const MirCgu *cgu, bool multi,
              const EmitOptions *options, MsStrBuild *out, MsStrBuild *why) {
#ifdef EMIT_TRIPLE
  ms_strbuild_printf(out, "target triple = \"%s\"\n", EMIT_TRIPLE);
#endif
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {0};
  cx.module = module;
  cx.out = out;
  cx.layouts = &layouts;
  cx.data = data;
  cx.glue = glue;
  cx.cgu = multi ? cgu : NULL;
  cx.multi = multi;
  cx.wide_leaves = options->wide_leaves;
  cx.wide_hide = options->wide_hide;
  cx.poison_slots = options->poison_slots;

  EmitDebug debug;
  uint32_t total_scopes = 0;
  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    total_scopes += (uint32_t)module->funcs.ptr[cgu->funcs[li]].scopes.len;
  }
  if (options->places) {
    emit_debug_init(&debug);
    cx.debug = &debug;
  }
  EmitHints hints;
  emit_hints_init(&hints, module);
  uint32_t scope_base = 0;
  bool ok = true;
  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    const uint32_t gfi = cgu->funcs[li];
    cx.func = &module->funcs.ptr[gfi];
    cx.why = NULL;
    cx.next = 0;
    cx.body_line = 0;
    cx.scope_base = scope_base;
    cx.body_scope = total_scopes + li + 1;
    cx.pure = emit_hint_pure(&cx, &hints, gfi);
    scope_base += (uint32_t)cx.func->scopes.len;
    if (emit_function(&cx, gfi)) {
      continue;
    }
    ms_strbuild_append(why, ms_names_span(&module->names, cx.func->name));
    ms_strbuild_printf(why, ": %s\n", cx.why != NULL ? cx.why : "unsupported");
    ok = false;
  }
  cx.func = NULL;
  if (ok && multi) {
    for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
      const uint32_t gfi = cgu->ref_funcs[ri];
      cx.pure = emit_hint_pure(&cx, &hints, gfi);
      emit_function_decl(&cx, gfi);
    }
  }
  emit_hints_free(&hints);
  if (ok) {
    emit_define_data(&cx, cgu->defines_data);
    emit_declarations(&cx);
    write_tbaa(cx.out);
    if (options->places) {
      emit_debug_finish(&cx, multi ? cgu_source_name(cgu) : source_name(module));
    }
    if (cgu->defines_main) {
      emit_entry_main(module, options->places, out);
    }
  }
  mir_layouts_free(&layouts);
  if (options->places) {
    emit_debug_free(&debug);
  }
  return ok;
}

void emit_compute_purity(const MirModule *module, uint32_t wide_leaves, uint8_t *out_pure) {
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  EmitCx cx = {.module = module, .layouts = &layouts, .wide_leaves = wide_leaves};
  EmitHints hints;
  emit_hints_init(&hints, module);
  for (uint32_t fi = 0; fi < module->funcs.len; fi++) {
    out_pure[fi] = emit_hint_pure(&cx, &hints, fi) ? 1 : 0;
  }
  emit_hints_free(&hints);
  mir_layouts_free(&layouts);
}

MsSpan emit_module_source_name(const MirModule *module) {
  return source_name(module);
}
