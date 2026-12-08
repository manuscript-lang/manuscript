/* compiler/mir/mir_symbols.c: canonical, order-independent linker symbol names for functions and static data.
 *
 * Function and static-data symbols must not depend on global discovery or lowering counters so that editing one
 * `.ms` file leaves every symbol referenced by unaffected files unchanged (enabling per-file `.o` cache hits). */
#include "compiler/mir/mir_data.h"
#include "compiler/mir/mir_print.h"
#include "compiler/mir/mir_tables.h"

#include "base/alloc.h"
#include "base/arena.h"
#include "base/parallel.h"
#include "base/sha256.h"
#include "base/sort.h"
#include "base/strbuild.h"

enum { FUNC_HASH_HEX = 12, DATA_HASH_HEX = 16, DATA_CONVERGE_ROUNDS = 4 };

typedef struct TyNameCache {
  MsArena arena;
  MsSpan *names;
  size_t len;
} TyNameCache;

static void ty_name_cache_init(TyNameCache *tc, const MirModule *module) {
  tc->arena = ms_arena_new();
  tc->len = module->types.kinds.len;
  tc->names = ms_alloc((tc->len + 1) * sizeof *tc->names);
  MsStrBuild scratch = ms_strbuild_new();
  for (size_t i = 0; i < tc->len; i++) {
    ms_strbuild_clear(&scratch);
    mir_print_ty(module, (MirTy)i, &scratch);
    tc->names[i] = ms_arena_copy(&tc->arena, ms_strbuild_span(&scratch));
  }
  ms_strbuild_free(&scratch);
}

static void ty_name_cache_free(TyNameCache *tc) {
  ms_free(tc->names);
  ms_arena_free(&tc->arena);
  tc->names = NULL;
  tc->len = 0;
}

static void hash_u8(MsSha256 *ctx, uint8_t value) {
  ms_sha256_update(ctx, ms_span_of(&value, 1));
}

static void hash_u32(MsSha256 *ctx, uint32_t value) {
  uint8_t buf[4];
  for (unsigned i = 0; i < 4; i++) {
    buf[i] = (uint8_t)(value >> (8 * i));
  }
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static void hash_u64(MsSha256 *ctx, uint64_t value) {
  uint8_t buf[8];
  for (unsigned i = 0; i < 8; i++) {
    buf[i] = (uint8_t)(value >> (8 * i));
  }
  ms_sha256_update(ctx, ms_span_of(buf, sizeof buf));
}

static void hash_span(MsSha256 *ctx, MsSpan span) {
  hash_u64(ctx, (uint64_t)span.len);
  ms_sha256_update(ctx, span);
}

static void hash_ty(MsSha256 *ctx, const TyNameCache *tc, MirTy ty) {
  hash_u32(ctx, mir_ty_scope(ty));
  const MirTy base = mir_ty_unscoped(ty);
  hash_span(ctx, base < tc->len ? tc->names[base] : ms_span_of(NULL, 0));
}

static bool is_digit(uint8_t c) {
  return c >= '0' && c <= '9';
}

static bool is_all_digits(const uint8_t *ptr, size_t len) {
  if (len == 0) return false;
  for (size_t i = 0; i < len; i++) {
    if (!is_digit(ptr[i])) return false;
  }
  return true;
}

/* Strips global numeric lowering/optimizer counters from compiler-generated function names so stems stay stable
 * across unrelated edits (`closure.<N>`, `*.closure.<N>`, `default.<N>`, `ms.glue.mir.<N>`, `*.direct.<N>`,
 * `close.exit.<T>.<T>[.t<T>]`, `close.drop.<T>`, `vtable.close.<T>`, `<hook>.<N>`). */
static void canonical_stem(MsSpan raw, bool synthesized, MsStrBuild *out, bool *generated) {
  ms_strbuild_clear(out);
  *generated = false;

  /* `ms.glue.mir.<N>[.suffix]` -> `ms.glue[.suffix]` */
  const MsSpan glue_pref = ms_span_of_text("ms.glue.mir.");
  if (ms_span_starts_with(raw, glue_pref) && raw.len > glue_pref.len && is_digit(raw.ptr[glue_pref.len])) {
    size_t at = glue_pref.len;
    while (at < raw.len && is_digit(raw.ptr[at])) at++;
    ms_strbuild_append_text(out, "ms.glue");
    if (at < raw.len) ms_strbuild_append(out, ms_span_of(raw.ptr + at, raw.len - at));
    *generated = true;
    return;
  }

  /* `close.exit.*`, `close.drop.*`, `vtable.close.*`: drop trailing numeric type-id segments (and `.t<N>`). */
  static const char *const close_prefixes[] = {"close.exit.pending.", "close.exit.", "close.drop.", "vtable.close."};
  for (size_t p = 0; p < MS_COUNT_OF(close_prefixes); p++) {
    const MsSpan pref = ms_span_of_text(close_prefixes[p]);
    if (ms_span_starts_with(raw, pref)) {
      ms_strbuild_append(out, ms_span_of(pref.ptr, pref.len - 1));
      *generated = true;
      return;
    }
  }

  /* Strip `.closure.<N>`, `closure.<N>`, `default.<N>`, `.direct.<N>` segments anywhere in the name. */
  size_t pos = 0;
  while (pos < raw.len) {
    size_t seg_end = pos;
    while (seg_end < raw.len && raw.ptr[seg_end] != '.') seg_end++;
    const MsSpan seg = ms_span_of(raw.ptr + pos, seg_end - pos);
    const bool drop_next_num = (ms_span_is_text(seg, "closure") || ms_span_is_text(seg, "default") ||
                                ms_span_is_text(seg, "direct")) &&
                               seg_end < raw.len;
    if (pos > 0) ms_strbuild_append_byte(out, '.');
    ms_strbuild_append(out, seg);
    pos = seg_end < raw.len ? seg_end + 1 : raw.len;
    if (drop_next_num && pos < raw.len) {
      size_t num_end = pos;
      while (num_end < raw.len && raw.ptr[num_end] != '.') num_end++;
      if (is_all_digits(raw.ptr + pos, num_end - pos)) {
        *generated = true;
        pos = num_end < raw.len ? num_end + 1 : raw.len;
      }
    }
  }

  /* Synthesized hooks (`text.<N>`, `json.<N>`, `tree.<N>`, `eq.<N>`, `hash.<N>`) with a trailing `.<N>`. */
  if (synthesized && !*generated) {
    const MsSpan cur = ms_strbuild_span(out);
    size_t last_dot = cur.len;
    while (last_dot > 0 && cur.ptr[last_dot - 1] != '.') last_dot--;
    if (last_dot > 1 && is_all_digits(cur.ptr + last_dot, cur.len - last_dot)) {
      MsStrBuild trimmed = ms_strbuild_new();
      ms_strbuild_append(&trimmed, ms_span_of(cur.ptr, last_dot - 1));
      ms_strbuild_clear(out);
      ms_strbuild_append(out, ms_strbuild_span(&trimmed));
      ms_strbuild_free(&trimmed);
      *generated = true;
    }
  }
}

/* Hashes a function's canonical signature (and canonical stem for target functions) without raw global IDs. */
static void hash_func_sig(MsSha256 *ctx, const MirFunc *fn, const TyNameCache *tc) {
  hash_u8(ctx, fn->kind);
  hash_u8(ctx, fn->glue ? 1 : 0);
  hash_u8(ctx, fn->ret_borrowed ? 1 : 0);
  hash_u8(ctx, fn->ret_view ? 1 : 0);
  hash_ty(ctx, tc, fn->ret);
  hash_u32(ctx, fn->nparams);
  for (uint32_t i = 0; i < fn->nparams; i++) {
    hash_ty(ctx, tc, fn->params[i].ty);
    hash_u8(ctx, fn->params[i].mode);
  }
  hash_u32(ctx, fn->ncaptures);
  for (uint32_t i = 0; i < fn->ncaptures; i++) {
    hash_ty(ctx, tc, fn->captures[i]);
  }
}

static void hash_target_shape(MsSha256 *ctx, const MirTarget *t) {
  hash_u32(ctx, t->block);
  hash_u32(ctx, t->nargs);
  for (uint32_t i = 0; i < t->nargs; i++) {
    hash_u32(ctx, t->args[i]);
  }
}

/* Hashes normalized instruction shape (opcodes, operand value ids, type names, literal/blob contents,
 * callee stems+sigs, terminator targets, and source line/col) with ZERO raw global IDs. */
static void hash_normalized_body(MsSha256 *ctx, const MirModule *module, const MirFunc *fn, const TyNameCache *tc,
                                 MsStrBuild *callee_stem) {
  hash_u32(ctx, fn->loc.line);
  hash_u32(ctx, fn->loc.col);
  hash_u64(ctx, (uint64_t)fn->blocks.len);
  for (size_t b = 0; b < fn->blocks.len; b++) {
    const MirBlockData *blk = &fn->blocks.ptr[b];
    hash_u64(ctx, (uint64_t)blk->params.len);
    for (size_t i = 0; i < blk->params.len; i++) {
      hash_u32(ctx, blk->params.ptr[i].value);
      hash_u8(ctx, blk->params.ptr[i].mode);
      hash_ty(ctx, tc, mir_value_ty(fn, blk->params.ptr[i].value));
    }
    hash_u64(ctx, (uint64_t)blk->insts.len);
    for (size_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      hash_u8(ctx, inst->op);
      hash_u32(ctx, inst->res);
      hash_u32(ctx, inst->nargs);
      for (uint32_t a = 0; a < inst->nargs; a++) {
        hash_u32(ctx, inst->args[a]);
      }
      if (inst->res != MIR_NONE) {
        hash_ty(ctx, tc, mir_value_ty(fn, inst->res));
      }
      hash_u8(ctx, inst->imm.tag);
      if (inst->op == MOP_BytesLit) {
        const uint32_t id = (uint32_t)inst->imm.i;
        if (id < module->blobs.len) hash_span(ctx, module->blobs.ptr[id]);
        continue;
      }
      if (inst->op == MOP_ListConstView) {
        const uint32_t id = (uint32_t)inst->imm.i;
        if (id < module->list_consts.len) {
          const uint32_t start = module->list_consts.ptr[id].start;
          const uint32_t count = module->list_consts.ptr[id].count;
          hash_u32(ctx, count);
          for (uint32_t k = 0; k < count && (size_t)start + k < module->list_const_values.len; k++) {
            hash_u64(ctx, (uint64_t)module->list_const_values.ptr[start + k]);
          }
        }
        continue;
      }
      switch ((MirImmTag)inst->imm.tag) {
      case MI_INT:
      case MI_FLOAT:
        hash_u64(ctx, (uint64_t)inst->imm.i);
        break;
      case MI_BOOL:
      case MI_CC:
      case MI_IDX:
        hash_u32(ctx, inst->imm.a);
        break;
      case MI_STR:
        hash_span(ctx, ms_names_span(&module->strings, inst->imm.a));
        break;
      case MI_FUNC:
        if (inst->imm.a < module->funcs.len) {
          const MirFunc *target = &module->funcs.ptr[inst->imm.a];
          bool gen = false;
          const bool synth = target->glue || target->loc.file >= module->files.len;
          const MsName raw_name = target->display != MS_NAME_EMPTY ? target->display : target->name;
          canonical_stem(ms_names_span(&module->names, raw_name), synth, callee_stem, &gen);
          hash_span(ctx, ms_strbuild_span(callee_stem));
          if (target->loc.file < module->files.len) hash_span(ctx, module->files.ptr[target->loc.file]);
          hash_func_sig(ctx, target, tc);
        }
        break;
      case MI_EXT:
        if (inst->imm.a < module->externs.len) {
          hash_span(ctx, ms_names_span(&module->names, module->externs.ptr[inst->imm.a].name));
        }
        break;
      case MI_TY:
        hash_ty(ctx, tc, (MirTy)inst->imm.a);
        break;
      case MI_TYPE:
        if (inst->imm.a < module->type_defs.len) {
          hash_span(ctx, ms_names_span(&module->names, module->type_defs.ptr[inst->imm.a].name));
        }
        hash_u32(ctx, inst->imm.b);
        hash_u32(ctx, inst->imm.c);
        break;
      case MI_TYPEMASK:
        if (inst->imm.a < module->type_defs.len) {
          hash_span(ctx, ms_names_span(&module->names, module->type_defs.ptr[inst->imm.a].name));
        }
        if (inst->imm.c == 0) {
          hash_u32(ctx, inst->imm.b);
          hash_u32(ctx, 0);
        } else {
          hash_u32(ctx, inst->imm.c);
          for (uint32_t w = 0; w < inst->imm.c && (size_t)inst->imm.b + w < module->field_masks.len; w++) {
            hash_u32(ctx, module->field_masks.ptr[inst->imm.b + w]);
          }
        }
        break;
      case MI_FIELD:
        if (inst->imm.a < module->type_defs.len) {
          hash_span(ctx, ms_names_span(&module->names, module->type_defs.ptr[inst->imm.a].name));
        }
        hash_u32(ctx, inst->imm.b);
        hash_u32(ctx, inst->imm.c);
        break;
      case MI_CASE:
      case MI_ALTFIELD:
      case MI_ALTMASK:
        if (inst->imm.a < module->alts.len) {
          hash_span(ctx, ms_names_span(&module->names, module->alts.ptr[inst->imm.a].name));
        }
        hash_u32(ctx, inst->imm.b);
        hash_u32(ctx, inst->imm.c);
        break;
      case MI_VTABLE:
        if (inst->imm.a < module->vtables.len) {
          hash_span(ctx, ms_names_span(&module->names, module->vtables.ptr[inst->imm.a].name));
        }
        break;
      case MI_METHOD:
        if (inst->imm.a < module->ifaces.len) {
          hash_span(ctx, ms_names_span(&module->names, module->ifaces.ptr[inst->imm.a].name));
        }
        hash_u32(ctx, inst->imm.b);
        break;
      default:
        break;
      }
    }
    hash_u8(ctx, blk->term.kind);
    hash_u32(ctx, blk->term.value);
    hash_u8(ctx, blk->term.fault);
    hash_target_shape(ctx, &blk->term.a);
    hash_target_shape(ctx, &blk->term.b);
    hash_u32(ctx, blk->term.ncases);
    for (uint32_t c = 0; c < blk->term.ncases; c++) {
      hash_u64(ctx, (uint64_t)blk->term.cases[c].value);
      hash_target_shape(ctx, &blk->term.cases[c].target);
    }
  }
}

typedef struct FuncCand {
  uint32_t index;
  uint8_t digest[FUNC_HASH_HEX];
  bool hashed_body;
} FuncCand;

static int64_t cmp_func_cand(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  FuncCand left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  for (size_t i = 0; i < FUNC_HASH_HEX; i++) {
    if (left.digest[i] != right.digest[i]) {
      return left.digest[i] < right.digest[i] ? -1 : 1;
    }
  }
  return left.index < right.index ? -1 : (left.index > right.index ? 1 : 0);
}

static void compute_func_digest(const MirModule *module, const MirFunc *func, MsSpan stem, bool include_body,
                                const TyNameCache *tc, MsStrBuild *callee_stem, uint8_t out[FUNC_HASH_HEX]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_span(&ctx, ms_span_of_text(include_body ? "ms-fn-sym-b-v1" : "ms-fn-sym-v1"));
  if (func->loc.file < module->files.len) {
    hash_span(&ctx, module->files.ptr[func->loc.file]);
  } else {
    hash_span(&ctx, ms_span_of(NULL, 0));
  }
  hash_span(&ctx, stem);
  hash_func_sig(&ctx, func, tc);
  if (include_body) {
    hash_normalized_body(&ctx, module, func, tc, callee_stem);
  }
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, full);
  __builtin_memcpy(out, full, FUNC_HASH_HEX);
}

typedef struct NameSymPool {
  const MirModule *module;
  const TyNameCache *tc;
  const uint32_t *internal_ids;
  MsStrBuild *stems;
  FuncCand *cands;
  MsStrBuild scratch[MS_PARALLEL_MAX_WORKERS];
} NameSymPool;

static void name_sym_worker(void *ctx, size_t worker, size_t pos) {
  NameSymPool *p = ctx;
  const uint32_t index = p->internal_ids[pos];
  const MirFunc *func = &p->module->funcs.ptr[index];
  bool generated = false;
  const bool synthesized = func->glue || func->loc.file >= p->module->files.len;
  canonical_stem(ms_names_span(&p->module->names, func->name), synthesized, &p->stems[index], &generated);
  const bool include_body =
      generated || func->glue || func->kind != MFK_NORMAL || func->loc.file >= p->module->files.len;
  FuncCand c = {.index = index, .hashed_body = include_body};
  compute_func_digest(p->module, func, ms_strbuild_span(&p->stems[index]), include_body, p->tc, &p->scratch[worker],
                      c.digest);
  p->cands[pos] = c;
}

void mir_name_symbols(MirModule *module) {
  const uint32_t nfuncs = (uint32_t)module->funcs.len;
  TyNameCache tc;
  ty_name_cache_init(&tc, module);
  MsStrBuild *stems = ms_alloc((size_t)(nfuncs + 1) * sizeof *stems);
  uint32_t *internal_ids = ms_alloc((size_t)(nfuncs + 1) * sizeof *internal_ids);
  FuncCand *cands = ms_alloc((size_t)(nfuncs + 1) * sizeof *cands);
  MsStrBuild candidate = ms_strbuild_new();
  MsStrBuild rehash_scratch = ms_strbuild_new();
  MsNames used;
  ms_names_init(&used);

  /* Reserve entry and exported names first so internal symbols never collide with them. */
  if (module->entry < nfuncs) {
    (void)ms_names_intern(&used, ms_span_of_text(MIR_ENTRY_SYMBOL));
  }
  uint32_t ninternal = 0;
  for (uint32_t index = 0; index < nfuncs; index++) {
    stems[index] = ms_strbuild_new();
    MirFunc *func = &module->funcs.ptr[index];
    if (func->display == MS_NAME_EMPTY) {
      func->display = func->name;
    }
    if (index == module->entry) {
      func->name = mir_name(module, ms_span_of_text(MIR_ENTRY_SYMBOL));
    } else if (func->linkage == ML_EXPORT) {
      (void)ms_names_intern(&used, ms_names_span(&module->names, func->name));
    } else {
      internal_ids[ninternal++] = index;
    }
  }

  /* Pass 1: compute canonical stems & primary digests for all internal functions in parallel. */
  NameSymPool pool = {.module = module, .tc = &tc, .internal_ids = internal_ids, .stems = stems, .cands = cands};
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) pool.scratch[w] = ms_strbuild_new();
  (void)ms_parallel_for(ninternal, 32, name_sym_worker, &pool);
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) ms_strbuild_free(&pool.scratch[w]);

  /* Detect any Pass 1 collisions (e.g. closure-specialized callees sharing name+sig) and rehash colliding
   * entries with `include_body = true` so they disambiguate stably without order-dependent `.1` suffixes. */
  if (ninternal > 1) {
    ms_sort((uint8_t *)cands, ninternal, sizeof *cands, cmp_func_cand, NULL);
    bool rehashed = false;
    for (uint32_t i = 0; i < ninternal;) {
      uint32_t j = i + 1;
      while (j < ninternal && __builtin_memcmp(cands[i].digest, cands[j].digest, FUNC_HASH_HEX) == 0) {
        j++;
      }
      if (j - i > 1) {
        for (uint32_t k = i; k < j; k++) {
          if (!cands[k].hashed_body) {
            const uint32_t fi = cands[k].index;
            compute_func_digest(module, &module->funcs.ptr[fi], ms_strbuild_span(&stems[fi]), true, &tc,
                                &rehash_scratch, cands[k].digest);
            cands[k].hashed_body = true;
            rehashed = true;
          }
        }
      }
      i = j;
    }
    if (rehashed) {
      ms_sort((uint8_t *)cands, ninternal, sizeof *cands, cmp_func_cand, NULL);
    }
  }

  for (uint32_t k = 0; k < ninternal; k++) {
    const uint32_t fi = cands[k].index;
    MirFunc *func = &module->funcs.ptr[fi];
    for (uint32_t disambig = 0;; disambig++) {
      ms_strbuild_clear(&candidate);
      ms_strbuild_append(&candidate, ms_strbuild_span(&stems[fi]));
      ms_strbuild_append_byte(&candidate, '.');
      ms_strbuild_append(&candidate, ms_span_of(cands[k].digest, FUNC_HASH_HEX));
      if (disambig > 0) {
        ms_strbuild_printf(&candidate, ".%u", disambig);
      }
      MsName existing = 0;
      if (!ms_names_find(&used, ms_strbuild_span(&candidate), &existing)) {
        (void)ms_names_intern(&used, ms_strbuild_span(&candidate));
        func->name = mir_name(module, ms_strbuild_span(&candidate));
        break;
      }
    }
  }

  for (uint32_t index = 0; index < nfuncs; index++) {
    ms_strbuild_free(&stems[index]);
  }
  ms_free(stems);
  ms_free(internal_ids);
  ms_free(cands);
  ms_names_free(&used);
  ms_strbuild_free(&candidate);
  ms_strbuild_free(&rehash_scratch);
  ty_name_cache_free(&tc);
}

/* Builds a canonical semantic provenance tag for each `MirDataSym` (desc type name, shape type name,
 * alt unit case name, vtable name) so structurally identical descriptors/units never collide by discovery order. */
static void build_data_provenance(const MirModule *module, const MirData *data, MsStrBuild *prov) {
  MsStrBuild scratch = ms_strbuild_new();
  for (size_t i = 0; i < data->vtables.len; i++) {
    const uint32_t sym = data->vtables.ptr[i];
    if (sym < data->syms.len && i < module->vtables.len) {
      ms_strbuild_append_text(&prov[sym], "vt:");
      ms_strbuild_append(&prov[sym], ms_names_span(&module->names, module->vtables.ptr[i].name));
      ms_strbuild_append_byte(&prov[sym], ';');
    }
  }
  for (size_t i = 0; i < data->units.len; i++) {
    const uint32_t sym = data->units.ptr[i].sym;
    const uint32_t alt = data->units.ptr[i].alt;
    const uint32_t ci = data->units.ptr[i].case_index;
    if (sym < data->syms.len && alt < module->alts.len && ci < module->alts.ptr[alt].ncases) {
      ms_strbuild_append_text(&prov[sym], "unit:");
      ms_strbuild_append(&prov[sym], ms_names_span(&module->names, module->alts.ptr[alt].name));
      ms_strbuild_append_byte(&prov[sym], ':');
      ms_strbuild_append(&prov[sym], ms_names_span(&module->names, module->alts.ptr[alt].cases[ci].name));
      ms_strbuild_append_byte(&prov[sym], ';');
    }
  }
  size_t cursor = 0;
  MirTy key = 0;
  MirRef *val = NULL;
  while (mir_desc_map_next(&data->descs, &cursor, &key, &val)) {
    if (val->kind == MREF_DATA && val->index < data->syms.len) {
      ms_strbuild_clear(&scratch);
      mir_print_ty(module, mir_ty_unscoped(key), &scratch);
      ms_strbuild_append_text(&prov[val->index], "desc:");
      ms_strbuild_append(&prov[val->index], ms_strbuild_span(&scratch));
      ms_strbuild_append_byte(&prov[val->index], ';');
    }
  }
  cursor = 0;
  while (mir_desc_map_next(&data->shapes, &cursor, &key, &val)) {
    if (val->kind == MREF_DATA && val->index < data->syms.len) {
      ms_strbuild_clear(&scratch);
      mir_print_ty(module, mir_ty_unscoped(key), &scratch);
      ms_strbuild_append_text(&prov[val->index], "shape:");
      ms_strbuild_append(&prov[val->index], ms_strbuild_span(&scratch));
      ms_strbuild_append_byte(&prov[val->index], ';');
    }
  }
  ms_strbuild_free(&scratch);
}

typedef struct DataHashPool {
  const MirModule *module;
  const MirData *data;
  const MsStrBuild *prov;
  uint8_t (*cur)[DATA_HASH_HEX];
  uint8_t (*next)[DATA_HASH_HEX];
  size_t count;
  bool any_reloc[MS_PARALLEL_MAX_WORKERS];
} DataHashPool;

static void data_round0_worker(void *ctx, size_t worker, size_t i) {
  (void)worker;
  DataHashPool *p = ctx;
  const MirDataSym *sym = &p->data->syms.ptr[i];
  MsSha256 h;
  ms_sha256_init(&h);
  hash_span(&h, ms_span_of_text("ms-data-r0-v1"));
  hash_span(&h, ms_strbuild_span(&p->prov[i]));
  hash_u32(&h, sym->size);
  hash_u32(&h, sym->align);
  hash_u8(&h, sym->writable ? 1 : 0);
  hash_span(&h, sym->bytes);
  hash_u32(&h, sym->nrelocs);
  for (uint32_t r = 0; r < sym->nrelocs; r++) {
    const MirReloc *rel = &sym->relocs[r];
    hash_u32(&h, rel->offset);
    hash_u8(&h, (uint8_t)rel->to.kind);
    if (rel->to.kind == MREF_FUNC && rel->to.index < p->module->funcs.len) {
      hash_span(&h, ms_names_span(&p->module->names, p->module->funcs.ptr[rel->to.index].name));
    } else if (rel->to.kind == MREF_RUNTIME) {
      hash_span(&h, rel->to.runtime);
    }
  }
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&h, full);
  __builtin_memcpy(p->cur[i], full, DATA_HASH_HEX);
}

static void data_prop_worker(void *ctx, size_t worker, size_t i) {
  DataHashPool *p = ctx;
  const MirDataSym *sym = &p->data->syms.ptr[i];
  MsSha256 h;
  ms_sha256_init(&h);
  hash_span(&h, ms_span_of_text("ms-data-prop-v1"));
  hash_span(&h, ms_span_of(p->cur[i], DATA_HASH_HEX));
  for (uint32_t r = 0; r < sym->nrelocs; r++) {
    const MirReloc *rel = &sym->relocs[r];
    if (rel->to.kind == MREF_DATA && rel->to.index < p->count) {
      p->any_reloc[worker] = true;
      hash_u32(&h, rel->offset);
      hash_span(&h, ms_span_of(p->cur[rel->to.index], DATA_HASH_HEX));
    }
  }
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&h, full);
  __builtin_memcpy(p->next[i], full, DATA_HASH_HEX);
}

typedef struct DataOrderItem {
  uint32_t old_idx;
  MsSpan name;
} DataOrderItem;

static int64_t cmp_data_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  DataOrderItem left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  const int64_t c = ms_span_compare(left.name, right.name);
  if (c != 0) return c;
  return left.old_idx < right.old_idx ? -1 : (left.old_idx > right.old_idx ? 1 : 0);
}

static void remap_id_list(MirIdList *list, const uint32_t *old_to_new, size_t count) {
  for (size_t i = 0; i < list->len; i++) {
    if (list->ptr[i] < count) {
      list->ptr[i] = old_to_new[list->ptr[i]];
    }
  }
}

static void remap_desc_map(MirDescMap *map, const uint32_t *old_to_new, size_t count) {
  size_t cursor = 0;
  MirTy key = 0;
  MirRef *val = NULL;
  while (mir_desc_map_next(map, &cursor, &key, &val)) {
    if (val->kind == MREF_DATA && val->index < count) {
      val->index = old_to_new[val->index];
    }
  }
}

/* Sorts `data->syms` canonically by `sym->name` and remaps every `MREF_DATA` index so emitters and cache keys
 * observe identical order regardless of symbol discovery order. */
static void sort_data_syms(MirData *data) {
  const size_t count = data->syms.len;
  if (count <= 1) return;
  DataOrderItem *order = ms_alloc(count * sizeof *order);
  for (size_t i = 0; i < count; i++) {
    order[i] = (DataOrderItem){.old_idx = (uint32_t)i, .name = data->syms.ptr[i].name};
  }
  ms_sort((uint8_t *)order, count, sizeof *order, cmp_data_order, NULL);

  uint32_t *old_to_new = ms_alloc(count * sizeof *old_to_new);
  MirDataSym *sorted = ms_alloc(count * sizeof *sorted);
  for (size_t i = 0; i < count; i++) {
    old_to_new[order[i].old_idx] = (uint32_t)i;
    sorted[i] = data->syms.ptr[order[i].old_idx];
  }
  __builtin_memcpy(data->syms.ptr, sorted, count * sizeof *sorted);
  ms_free(sorted);
  ms_free(order);

  for (size_t i = 0; i < count; i++) {
    MirDataSym *sym = &data->syms.ptr[i];
    for (uint32_t r = 0; r < sym->nrelocs; r++) {
      if (sym->relocs[r].to.kind == MREF_DATA && sym->relocs[r].to.index < count) {
        sym->relocs[r].to.index = old_to_new[sym->relocs[r].to.index];
      }
    }
  }
  remap_id_list(&data->vtables, old_to_new, count);
  remap_id_list(&data->blobs, old_to_new, count);
  remap_id_list(&data->list_consts, old_to_new, count);
  remap_id_list(&data->strings, old_to_new, count);
  for (size_t i = 0; i < data->units.len; i++) {
    if (data->units.ptr[i].sym < count) {
      data->units.ptr[i].sym = old_to_new[data->units.ptr[i].sym];
    }
  }
  remap_desc_map(&data->descs, old_to_new, count);
  remap_desc_map(&data->shapes, old_to_new, count);
  ms_free(old_to_new);
}

void mir_data_name_symbols(MirModule *module, MirData *data) {
  if (data == NULL || data->syms.len == 0) {
    return;
  }
  const size_t count = data->syms.len;
  MsStrBuild *prov = ms_alloc(count * sizeof *prov);
  for (size_t i = 0; i < count; i++) {
    prov[i] = ms_strbuild_new();
  }
  build_data_provenance(module, data, prov);

  uint8_t (*cur)[DATA_HASH_HEX] = ms_alloc(count * sizeof *cur);
  uint8_t (*next)[DATA_HASH_HEX] = ms_alloc(count * sizeof *next);

  DataHashPool pool = {.module = module, .data = data, .prov = prov, .cur = cur, .next = next, .count = count};
  (void)ms_parallel_for(count, 64, data_round0_worker, &pool);

  /* Iterative rounds propagate MREF_DATA target digests across multi-hop reloc graphs (shapes -> hooks -> descs). */
  for (unsigned round = 0; round < DATA_CONVERGE_ROUNDS; round++) {
    __builtin_memset(pool.any_reloc, 0, sizeof pool.any_reloc);
    (void)ms_parallel_for(count, 64, data_prop_worker, &pool);
    uint8_t (*tmp)[DATA_HASH_HEX] = pool.cur;
    pool.cur = pool.next;
    pool.next = tmp;
    bool any = false;
    for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
      any = any || pool.any_reloc[w];
    }
    if (!any) {
      break;
    }
  }
  cur = pool.cur;
  next = pool.next;

  MsNames used;
  ms_names_init(&used);
  MsStrBuild candidate = ms_strbuild_new();
  for (size_t i = 0; i < count; i++) {
    MirDataSym *sym = &data->syms.ptr[i];
    for (uint32_t disambig = 0;; disambig++) {
      ms_strbuild_clear(&candidate);
      ms_strbuild_append_text(&candidate, "ms.d.");
      ms_strbuild_append(&candidate, ms_span_of(cur[i], DATA_HASH_HEX));
      if (disambig > 0) {
        ms_strbuild_printf(&candidate, ".%u", disambig);
      }
      MsName existing = 0;
      if (!ms_names_find(&used, ms_strbuild_span(&candidate), &existing)) {
        (void)ms_names_intern(&used, ms_strbuild_span(&candidate));
        sym->name = ms_arena_copy(&module->arena, ms_strbuild_span(&candidate));
        break;
      }
    }
  }

  sort_data_syms(data);

  for (size_t i = 0; i < count; i++) {
    ms_strbuild_free(&prov[i]);
  }
  ms_free(prov);
  ms_strbuild_free(&candidate);
  ms_names_free(&used);
  ms_free(cur);
  ms_free(next);
}
