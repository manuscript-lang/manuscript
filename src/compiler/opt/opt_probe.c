/* opt_probe.c: inline map/set probes (`opt_probe`), split-view rewriting (`opt_splitview`), single-field record
 * loads (`opt_fieldload`), and gated exit drops (`opt_exit_drops`). */
#include "base/safe.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/opt/opt_internal.h"

/* ---- opt_probe ---- */

enum { PB_SLOTS = 0, PB_INDEX = 8, PB_LEN = 16, PB_MASK = 40 };
#define PB_LIVE INT64_MIN
#define PB_K0 ((int64_t)UINT64_C(0x9e3779b97f4a7c15))
#define PB_K1 ((int64_t)UINT64_C(0xff51afd7ed558ccd))

typedef enum PbAnswer { PA_ADDRESS, PA_CONTAINS, PA_GET, PA_GET_OR } PbAnswer;

typedef struct PbShape {
  int64_t stride, value_at;
  bool text;
} PbShape;

static bool pb_shape(uint8_t role, PbShape *out) {
  switch (role) {
  case MR_MAP_PROBE_INT: *out = (PbShape){24, 16, false}; return true;
  case MR_MAP_PROBE_STR: *out = (PbShape){32, 24, true}; return true;
  case MR_SET_PROBE_INT: *out = (PbShape){16, 8, false}; return true;
  case MR_SET_PROBE_STR: *out = (PbShape){24, 8, true}; return true;
  default: return false;
  }
}

static MirTy pb_desc_type(const MirFunc *f, MirValue desc) {
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (inst->res == desc) {
        return inst->op == MOP_TypeDesc && inst->imm.tag == MI_TY ? (MirTy)inst->imm.a : MIR_NONE;
      }
    }
  }
  return MIR_NONE;
}

static bool pb_fit_value(MirLayouts *layouts, const MirFunc *f, const MirInst *call, bool set, PbShape *shape) {
  if (set) {
    return true;
  }
  const MirTy value = pb_desc_type(f, call->args[2]);
  if (value == MIR_NONE) {
    return false;
  }
  const MirMemLayout mem = mir_type_mem(layouts, value);
  if (mem.align > 8) {
    return false;
  }
  const int64_t key_end = shape->text ? 24 : 16;
  const int64_t at = (key_end + (int64_t)mem.align - 1) / (int64_t)mem.align * (int64_t)mem.align;
  shape->value_at = at;
  shape->stride = (at + (int64_t)mem.size + 7) / 8 * 8;
  return true;
}

static MirValue pb_fold(MirBuilder *b, MirValue x, int64_t m) {
  const MirValue k = mir_b_iconst(b, m);
  return mir_b_binop(b, MOP_Xor, mir_b_binop(b, MOP_IMul, x, k), mir_b_binop(b, MOP_UMulHi, x, k));
}

static MirValue pb_string_hash(MirBuilder *b, MirModule *m, MirValue key, MirValue k) {
  const MirValue w0 = ob_load(b, key, 0, MIR_INT), w1 = ob_load(b, key, OPT_STR_WORD, MIR_INT);
  const MirValue is_inline = ob_icmp_k(b, MCC_EQ, ob_int(b, MOP_Ushr, w1, OPT_STR_TAG_SHIFT), 1);
  const MirBlock shorter = mir_b_new_block(b), longer = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirVar hash = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_cond_seal(b, is_inline, shorter, longer);
  mir_b_switch_to(b, longer);
  const MirValue size = ob_int(b, MOP_And, w1, OPT_STR_LEN_MASK);
  const MirBlock fold_in = mir_b_new_block(b), call = mir_b_new_block(b);
  const MirBlock header = mir_b_new_block(b), body = mir_b_new_block(b), tail = mir_b_new_block(b);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GE, size, 16), fold_in, call);
  mir_b_switch_to(b, call);
  const MirTy str_param[1] = {MIR_STR};
  const uint32_t ext = mir_extern_get(m, ms_span_of_text("msrt_string_hash"), str_param, 1, MIR_INT, true, MR_NONE);
  mir_b_def_var(b, hash, mir_b_call_rt1(b, ext, k));
  mir_b_jmp(b, done);
  mir_b_switch_to(b, fold_in);
  const MirValue data = ob_load(b, key, 0, MIR_PTR);
  const MirValue h0 = ob_int(b, MOP_Xor, ob_int(b, MOP_IMul, size, PB_K1), PB_K0);
  const MirVar acc = mir_b_declare_var(b, MIR_INT, MM_BORROW), at = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, acc, h0);
  mir_b_def_var(b, at, mir_b_iconst(b, 0));
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue i = mir_b_use_var(b, at);
  const MirValue end = ob_int(b, MOP_IAdd, i, 8);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LE, end, size), body, tail);
  const MirValue word = ob_loadu(b, ob_past(b, data, i), 8);
  mir_b_def_var(b, acc, pb_fold(b, mir_b_binop(b, MOP_Xor, mir_b_use_var(b, acc), word), PB_K1));
  mir_b_def_var(b, at, end);
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_switch_to(b, tail);
  const MirValue last = ob_loadu(b, ob_past(b, data, ob_int(b, MOP_ISub, size, 8)), 8);
  mir_b_def_var(b, hash, pb_fold(b, mir_b_binop(b, MOP_Xor, mir_b_use_var(b, acc), last), PB_K0));
  mir_b_jmp(b, done);
  mir_b_switch_to(b, shorter);
  const MirValue n = ob_int(b, MOP_And, ob_int(b, MOP_Ushr, w1, OPT_STR_INLINE_LEN_SHIFT), OPT_STR_INLINE_MAX);
  const MirValue high = ob_int(b, MOP_And, w1, (INT64_C(1) << OPT_STR_INLINE_LEN_SHIFT) - 1);
  const MirValue s0 = ob_int(b, MOP_Xor, ob_int(b, MOP_IMul, n, PB_K1), PB_K0);
  const MirValue h1 = pb_fold(b, mir_b_binop(b, MOP_Xor, s0, w0), PB_K1);
  mir_b_def_var(b, hash, pb_fold(b, mir_b_binop(b, MOP_Xor, h1, high), PB_K0));
  mir_b_jmp(b, done);
  mir_b_enter(b, done);
  return mir_b_use_var(b, hash);
}

static MirValue pb_text_matches(MirBuilder *b, MirModule *m, MirValue slot, MirValue key, MirValue k, MirValue h) {
  const MirBlock words = mir_b_new_block(b), compare = mir_b_new_block(b), matched = mir_b_new_block(b);
  const MirVar verdict = mir_b_declare_var(b, MIR_BOOL, MM_BORROW);
  mir_b_def_var(b, verdict, mir_b_bconst(b, false));
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, ob_load(b, slot, 0, MIR_INT), h), words, matched);
  const MirValue e0 = mir_b_icmp(b, MCC_EQ, ob_load(b, slot, 8, MIR_INT), ob_load(b, key, 0, MIR_INT));
  const MirValue e1 = mir_b_icmp(b, MCC_EQ, ob_load(b, slot, 16, MIR_INT), ob_load(b, key, 8, MIR_INT));
  mir_b_def_var(b, verdict, mir_b_bconst(b, true));
  mir_b_cond_seal(b, ob_and(b, e0, e1), matched, compare);
  mir_b_switch_to(b, compare);
  const MirValue sw = ob_load(b, slot, 16, MIR_INT), kw = ob_load(b, key, 8, MIR_INT);
  const MirValue sn = ob_int(b, MOP_And, sw, OPT_STR_LEN_MASK), kn = ob_int(b, MOP_And, kw, OPT_STR_LEN_MASK);
  const MirValue one = mir_b_iconst(b, 1);
  const MirValue sf = mir_b_icmp(b, MCC_NE, ob_int(b, MOP_Ushr, sw, OPT_STR_TAG_SHIFT), one);
  const MirValue kf = mir_b_icmp(b, MCC_NE, ob_int(b, MOP_Ushr, kw, OPT_STR_TAG_SHIFT), one);
  const MirValue conds[3] = {mir_b_icmp(b, MCC_EQ, sn, kn), ob_icmp_k(b, MCC_GE, sn, 16), ob_icmp_k(b, MCC_LE, sn, 32)};
  MirValue wide = ob_and(b, sf, kf);
  for (uint32_t i = 0; i < 3; i++) {
    wide = ob_and(b, wide, conds[i]);
  }
  const MirBlock blocks = mir_b_new_block(b), general = mir_b_new_block(b);
  mir_b_cond_enter(b, wide, blocks, general);
  const MirValue sp = ob_load(b, slot, 8, MIR_PTR), kp = ob_load(b, key, 0, MIR_PTR);
  const MirValue offsets[4] = {MIR_NONE, mir_b_iconst(b, 8), ob_int(b, MOP_ISub, sn, 16), ob_int(b, MOP_ISub, sn, 8)};
  MirValue all = mir_b_bconst(b, true);
  for (uint32_t i = 0; i < 4; i++) {
    const MirValue x = i == 0 ? sp : ob_past(b, sp, offsets[i]);
    const MirValue y = i == 0 ? kp : ob_past(b, kp, offsets[i]);
    all = ob_and(b, all, mir_b_icmp(b, MCC_EQ, ob_loadu(b, x, 8), ob_loadu(b, y, 8)));
  }
  mir_b_def_var(b, verdict, all);
  mir_b_jmp(b, matched);
  mir_b_switch_to(b, general);
  const MirTy two_strs[2] = {MIR_STR, MIR_STR};
  const uint32_t eq = mir_extern_get(m, ms_span_of_text("msrt_string_eq"), two_strs, 2, MIR_BOOL, true, MR_STRING_EQ);
  mir_b_def_var(b, verdict, mir_b_call_rt2(b, eq, ob_load(b, slot, 8, MIR_STR), k));
  mir_b_jmp(b, matched);
  mir_b_enter(b, matched);
  return mir_b_use_var(b, verdict);
}

static MirValue pb_find(MirBuilder *b, MirModule *m, const PbShape *shape, MirValue map, MirValue key, MirValue text) {
  const MirValue null = mir_b_ptr_null(b);
  const MirBlock go = mir_b_new_block(b), hit = mir_b_new_block(b), miss = mir_b_new_block(b);
  const MirValue len = ob_load(b, map, PB_LEN, MIR_INT);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_EQ, len, 0), miss, go);
  mir_b_switch_to(b, go);
  const MirValue k = shape->text ? text : ob_load(b, key, 0, MIR_INT);
  MirValue h;
  if (shape->text) {
    h = pb_string_hash(b, m, key, k);
  } else {
    const MirValue x = ob_int(b, MOP_Xor, k, PB_K0);
    h = mir_b_binop(b, MOP_Xor, ob_int(b, MOP_IMul, x, PB_K1), mir_b_binop(b, MOP_UMulHi, x, mir_b_iconst(b, PB_K1)));
  }
  h = ob_int(b, MOP_Or, h, PB_LIVE);
  const MirValue index = ob_load(b, map, PB_INDEX, MIR_PTR);
  const MirValue slots = ob_load(b, map, PB_SLOTS, MIR_PTR);
  const MirValue mask = ob_load(b, map, PB_MASK, MIR_INT);
  const MirValue start = ob_and(b, mir_b_binop(b, MOP_Xor, h, ob_int(b, MOP_Ushr, h, 32)), mask);
  const MirVar pos = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, pos, start);
  const MirBlock header = mir_b_new_block(b), tagged = mir_b_new_block(b), check = mir_b_new_block(b);
  const MirBlock next = mir_b_new_block(b);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue at = mir_b_use_var(b, pos);
  const MirValue entry = mir_b_load(b, ob_past(b, index, ob_int(b, MOP_Shl, at, 3)), MIR_INT);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_EQ, entry, 0), miss, tagged);
  mir_b_switch_to(b, tagged);
  const MirValue diff = mir_b_binop(b, MOP_Xor, entry, h);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_EQ, ob_int(b, MOP_Ushr, diff, 32), 0), check, next);
  const MirValue number = ob_int(b, MOP_ISub, ob_int(b, MOP_And, entry, 0xffffffff), 1);
  const MirValue slot = ob_past(b, slots, ob_int(b, MOP_IMul, number, shape->stride));
  const MirValue found =
      shape->text ? pb_text_matches(b, m, slot, key, k, h) : mir_b_icmp(b, MCC_EQ, ob_load(b, slot, 8, MIR_INT), k);
  mir_b_cond_seal(b, found, hit, next);
  mir_b_switch_to(b, next);
  mir_b_def_var(b, pos, ob_and(b, ob_int(b, MOP_IAdd, at, 1), mask));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  const MirVar out = mir_b_declare_var(b, MIR_PTR, MM_BORROW);
  const MirBlock done = mir_b_new_block(b);
  mir_b_switch_to(b, miss);
  mir_b_def_var(b, out, null);
  mir_b_jmp(b, done);
  mir_b_switch_to(b, hit);
  mir_b_def_var(b, out, ob_add(b, slot, shape->value_at));
  mir_b_jmp(b, done);
  mir_b_enter(b, done);
  return mir_b_use_var(b, out);
}

static MirValue pb_answer(MirBuilder *b, PbAnswer answer, MirValue p, MirValue out, MirValue fallback) {
  if (answer == PA_ADDRESS) {
    return p;
  }
  const MirValue missing = mir_b_ptr_is_null(b, p);
  if (answer == PA_GET_OR) {
    const MirBlock hit = mir_b_new_block(b), miss = mir_b_new_block(b), done = mir_b_new_block(b);
    const MirVar word = mir_b_declare_var(b, MIR_INT, MM_BORROW);
    mir_b_cond_seal(b, missing, miss, hit);
    mir_b_switch_to(b, hit);
    mir_b_def_var(b, word, ob_load(b, p, 0, MIR_INT));
    mir_b_jmp(b, done);
    mir_b_switch_to(b, miss);
    mir_b_def_var(b, word, ob_load(b, fallback, 0, MIR_INT));
    mir_b_jmp(b, done);
    mir_b_enter(b, done);
    mir_b_store(b, out, mir_b_use_var(b, word));
    return MIR_NONE;
  }
  if (answer == PA_CONTAINS) {
    return mir_b_not(b, missing);
  }
  const MirBlock copy = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirVar verdict = mir_b_declare_var(b, MIR_BOOL, MM_BORROW);
  mir_b_def_var(b, verdict, mir_b_bconst(b, false));
  mir_b_cond_seal(b, missing, done, copy);
  mir_b_switch_to(b, copy);
  mir_b_store(b, out, ob_load(b, p, 0, MIR_INT));
  mir_b_def_var(b, verdict, mir_b_bconst(b, true));
  mir_b_jmp(b, done);
  mir_b_enter(b, done);
  return mir_b_use_var(b, verdict);
}

static uint32_t pb_build(MirModule *m, const PbShape *shape, PbAnswer answer, MirTy map_ty, MirTy key_ty, MirTy ret) {
  MirParam params[4] = {{map_ty, MM_BORROW}, {key_ty, MM_BORROW}, {MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  const uint32_t nparams = answer == PA_GET_OR ? 4 : answer == PA_GET ? 3 : 2;
  MirBuilder b;
  MsStrBuild name = ms_strbuild_new();
  ms_strbuild_printf(&name, "map_probe.%u", (uint32_t)m->funcs.len);
  mir_b_init_fast_path(&b, m, mir_name(m, ms_strbuild_span(&name)), params, nparams, ret);
  ms_strbuild_free(&name);
  MirValue ps[4];
  mir_b_params(&b, ps, nparams);
  const MirValue map = map_ty != MIR_PTR ? mir_b_slot_with(&b, map_ty, ps[0], false) : ps[0];
  MirValue key = ps[1], text = MIR_NONE;
  if (shape->text && key_ty == MIR_PTR) {
    text = ob_load(&b, key, 0, MIR_STR);
  } else if (shape->text) {
    text = ps[1];
    key = mir_b_slot_with(&b, MIR_STR, ps[1], false);
  }
  const MirValue p = pb_find(&b, m, shape, map, key, text);
  MirValue result = pb_answer(&b, answer, p, answer == PA_GET_OR ? ps[3] : ps[2], ps[2]);
  if (ret == MIR_UINT8) {
    const MirValue one = ob_flag(&b, MIR_UINT8, 1);
    const MirValue zero = ob_flag(&b, MIR_UINT8, 0);
    result = mir_b_select(&b, result, one, zero);
  }
  mir_b_ret(&b, result);
  return ob_finish(&b);
}

static bool pb_probe_of(const MirModule *m, uint32_t e, PbShape *shape, PbAnswer *answer) {
  const MirExtern *ext = &m->externs.ptr[e];
  if (!pb_shape(ext->role, shape)) {
    return false;
  }
  if (ext->ret == MIR_VOID && ext->nparams == 6) {
    *answer = PA_GET_OR;
  } else if (ext->ret == MIR_PTR) {
    *answer = PA_ADDRESS;
  } else if (ext->ret == MIR_BOOL || ext->ret == MIR_UINT8) {
    *answer = ext->nparams == 5 ? PA_GET : PA_CONTAINS;
  } else {
    return false;
  }
  return true;
}

typedef struct PbHelper {
  int64_t stride, value_at;
  uint8_t role;
  PbAnswer answer;
  MirTy map_ty, key_ty, ret;
  uint32_t func;
} PbHelper;

bool opt_probe(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  PbHelper *helpers = NULL;
  uint32_t nhelpers = 0, chelpers = 0;
  bool changed = false;
  MirLayouts layouts;
  bool layouts_ready = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        PbShape shape;
        PbAnswer answer;
        if (inst->op != MOP_CallRt || !pb_probe_of(m, inst->imm.a, &shape, &answer)) {
          continue;
        }
        const uint8_t role = m->externs.ptr[inst->imm.a].role;
        if (!layouts_ready) {
          mir_layouts_init(&layouts, m);
          layouts_ready = true;
        }
        const bool set = role == MR_SET_PROBE_INT || role == MR_SET_PROBE_STR;
        if (!pb_fit_value(&layouts, &m->funcs.ptr[fi], inst, set, &shape)) {
          continue;
        }
        const MirTy map_ty = mir_value_ty(&m->funcs.ptr[fi], inst->args[0]);
        const MirTy key_ty = mir_value_ty(&m->funcs.ptr[fi], inst->args[inst->nargs == 3 ? 2 : 3]);
        if (key_ty != MIR_PTR && !(shape.text && key_ty == MIR_STR)) {
          continue;
        }
        uint32_t helper = MIR_NONE;
        for (uint32_t h = 0; h < nhelpers; h++) {
          if (helpers[h].stride == shape.stride && helpers[h].value_at == shape.value_at && helpers[h].role == role &&
              helpers[h].answer == answer && helpers[h].map_ty == map_ty && helpers[h].key_ty == key_ty &&
              helpers[h].ret == m->externs.ptr[inst->imm.a].ret) {
            helper = helpers[h].func;
          }
        }
        if (helper == MIR_NONE) {
          helper = pb_build(m, &shape, answer, map_ty, key_ty, m->externs.ptr[inst->imm.a].ret);
          if (helper == MIR_NONE) {
            continue;
          }
          OPT_PUSH(&m->arena, helpers, nhelpers, chelpers, PbHelper,
                   ((PbHelper){shape.stride, shape.value_at, role, answer, map_ty, key_ty,
                               m->externs.ptr[inst->imm.a].ret, helper}));
          inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        }
        const uint32_t kept = answer == PA_GET_OR ? 4 : answer == PA_GET ? 3 : 2;
        MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, kept);
        args[0] = inst->args[0];
        args[1] = inst->args[inst->nargs == 3 ? 2 : 3];
        if (answer == PA_GET_OR) {
          args[2] = inst->args[4];
          args[3] = inst->args[5];
        } else if (answer == PA_GET) {
          args[2] = inst->args[4];
        }
        inst->args = args;
        inst->nargs = kept;
        inst->op = MOP_Call;
        inst->imm = (MirImm){.tag = MI_FUNC, .a = helper};
        changed = true;
      }
    }
  }
  if (layouts_ready) {
    mir_layouts_free(&layouts);
  }
  return changed;
}

/* ---- opt_splitview ---- */

enum { SV_FRAME_PIECES = 8 };
typedef enum SvPlan { SV_KEEP, SV_FIRST, SV_FRAME } SvPlan;

typedef struct SvGet {
  MirBlock block;
  uint32_t index;
} SvGet;

static bool is_zero_const(const MirFunc *f, MirValue v) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirInstList *insts = &f->blocks.ptr[b].insts;
    for (uint32_t i = 0; i < insts->len; i++) {
      if (insts->ptr[i].res == v) {
        return insts->ptr[i].op == MOP_IConst && insts->ptr[i].imm.i == 0;
      }
    }
  }
  return false;
}

static bool only_computes(const MirBlockData *blk, uint32_t from, uint32_t to) {
  for (uint32_t i = from; i < to; i++) {
    if ((mir_op_info[blk->insts.ptr[i].op].effects &
         (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP | MIR_E_ALLOC)) != 0) {
      return false;
    }
  }
  return true;
}

static MirBlock site_continuation(const MirModule *m, const MirFunc *f, MirBlock blk_index, uint32_t call) {
  const MirBlockData *blk = &f->blocks.ptr[blk_index];
  if (call + 2 != blk->insts.len || blk->term.kind != MT_CONDBR) {
    return MIR_NONE;
  }
  const MirInst *test = &blk->insts.ptr[call + 1];
  if (test->op != MOP_CallRt || test->imm.tag != MI_EXT || m->externs.ptr[test->imm.a].role != MR_UNWINDING ||
      test->res != blk->term.value) {
    return MIR_NONE;
  }
  const MirBlock next = blk->term.b.block;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirTerm *term = &f->blocks.ptr[b].term;
    if (b != blk_index && ((term->kind == MT_BR && term->a.block == next) ||
                           (term->kind == MT_CONDBR && (term->a.block == next || term->b.block == next)))) {
      return MIR_NONE;
    }
  }
  return next;
}

static SvPlan plan_of(const MirModule *m, const MirFunc *f, MirBlock blk_index, uint32_t call, MirValue l, SvGet *gets,
                      uint32_t *nget, uint32_t max) {
  const MirBlock after = site_continuation(m, f, blk_index, call);
  bool escapes = false, first_only = true;
  *nget = 0;
  for (uint32_t b = 0; b < f->blocks.len && !escapes; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len && !escapes; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (!opt_inst_uses(inst, l)) {
        continue;
      }
      if ((inst->op == MOP_Drop || inst->op == MOP_Forget) && inst->nargs == 1) {
        continue;
      }
      if (inst->op == MOP_ListLen && inst->nargs == 1) {
        first_only = false;
      } else if ((inst->op == MOP_ListGetU || inst->op == MOP_ListAddr || inst->op == MOP_ListAddrU) &&
                 inst->nargs == 2 && inst->args[0] == l && inst->args[1] != l) {
        first_only = false;
      } else if (inst->op == MOP_ListGet && inst->nargs == 2 && inst->args[0] == l && inst->args[1] != l) {
        const bool here = b == blk_index && i > call && only_computes(blk, call + 1, i);
        const bool past_site = after != MIR_NONE && b == after && only_computes(blk, 0, i);
        if ((here || past_site) && *nget < max && is_zero_const(f, inst->args[1])) {
          gets[(*nget)++] = (SvGet){.block = b, .index = i};
        } else {
          first_only = false;
        }
      } else {
        escapes = true;
      }
    }
    escapes = escapes || opt_term_uses(&blk->term, l);
  }
  return escapes ? SV_KEEP : (first_only && *nget > 0 ? SV_FIRST : SV_FRAME);
}

static MirTy frame_type(MirModule *m) {
  const MsName name = mir_name(m, ms_span_of_text("SplitFrame"));
  uint32_t id = mir_type_by_name(m, name);
  if (id == MIR_NONE) {
    id = mir_add_type(m, name);
    MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, SV_FRAME_PIECES);
    for (uint32_t k = 0; k < SV_FRAME_PIECES; k++) {
      fields[k] = (MirField){mir_name(m, ms_span_of_text("piece")), MIR_STR, 0, false};
    }
    m->type_defs.ptr[id].fields = fields;
    m->type_defs.ptr[id].nfields = SV_FRAME_PIECES;
  }
  return mir_ty_type(m, id);
}

static bool sv_rewrite_one(MirModule *m, MirFunc *f) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      MirInst *call = &f->blocks.ptr[b].insts.ptr[i];
      if (call->op != MOP_CallRt || call->imm.tag != MI_EXT || call->nargs != 2 || call->res == MIR_NONE ||
          m->externs.ptr[call->imm.a].twin != MTW_SPLIT_VIEW) {
        continue;
      }
      const MirTyData *list = mir_ty_data(m, mir_value_ty(f, call->res));
      if (list->kind != MK_LIST || list->elem != MIR_STR) {
        continue;
      }
      SvGet gets[8];
      uint32_t nget = 0;
      const SvPlan plan = plan_of(m, f, b, i, call->res, gets, &nget, 8);
      if (plan == SV_KEEP) {
        continue;
      }
      const MirValue text = call->args[0], separator = call->args[1], l = call->res;
      MirBlockData *blk = &f->blocks.ptr[b];
      if (plan == SV_FRAME) {
        const MirTy str_pair[3] = {MIR_STR, MIR_STR, MIR_PTR};
        const uint32_t into = mir_extern_get(m, ms_span_of_text("msrt_string_split_view_into"), str_pair, 3,
                                             mir_value_ty(f, l), false, MR_VIEW_RESULT);
        const MirValue buffer = mir_new_value(f, MIR_PTR);
        const MirInst slot = mir_inst(MOP_Slot, mir_imm_ty(frame_type(m)), buffer, call->loc, NULL, 0);
        mir_block_insert(blk, i, &slot);
        call = &blk->insts.ptr[i + 1];
        const MirValue args[3] = {text, separator, buffer};
        call->args = mir_args_copy(m, args, 3);
        call->nargs = 3;
        call->imm = mir_imm_ext(into);
        return true;
      }
      const MirTy str_pair[2] = {MIR_STR, MIR_STR};
      const uint32_t first =
          mir_extern_get(m, ms_span_of_text("msrt_string_split_first"), str_pair, 2, MIR_STR, false, MR_VIEW_RESULT);
      const MirValue piece = mir_new_value(f, MIR_STR);
      call->res = piece;
      call->imm = mir_imm_ext(first);
      for (uint32_t k = 0; k < nget; k++) {
        mir_func_replace_uses(f, f->blocks.ptr[gets[k].block].insts.ptr[gets[k].index].res, piece);
      }
      for (uint32_t k = 0; k < nget; k++) {
        if (gets[k].index == UINT32_MAX) {
          continue;
        }
        uint32_t dead[8];
        uint32_t ndead = 0;
        for (uint32_t j = k; j < nget; j++) {
          if (gets[j].block == gets[k].block) {
            dead[ndead++] = gets[j].index;
            gets[j].index = j == k ? gets[j].index : UINT32_MAX;
          }
        }
        mir_block_remove(&f->blocks.ptr[gets[k].block], dead, ndead);
        gets[k].index = UINT32_MAX;
      }
      for (uint32_t x = 0; x < f->blocks.len; x++) {
        MirBlockData *other = &f->blocks.ptr[x];
        for (uint32_t y = 0; y < other->insts.len; y++) {
          MirInst *inst = &other->insts.ptr[y];
          if ((inst->op == MOP_Drop || inst->op == MOP_Forget) && inst->nargs == 1 && inst->args[0] == l) {
            inst->args[0] = piece;
          }
        }
      }
      return true;
    }
  }
  return false;
}

bool opt_splitview(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    while (sv_rewrite_one(m, &m->funcs.ptr[fi])) {
      changed = true;
    }
  }
  return changed;
}

/* ---- opt_fieldload ---- */

static bool may_change_memory(const MirInst *inst) {
  return mir_op_is_call((MirOp)inst->op) || (mir_op_info[inst->op].effects & (MIR_E_WRITES | MIR_E_IO)) != 0;
}

static bool field_lies_alone(MirLayouts *layouts, uint32_t type_id, uint32_t field) {
  const MirTypeDef *def = &layouts->module->type_defs.ptr[type_id];
  const MsSpan field_leaves = mir_leaves(layouts, def->fields[field].ty);
  if (field_leaves.len == 0) {
    return false;
  }
  size_t total = 0;
  uint32_t start = 0;
  for (uint32_t i = 0; i < def->nfields; i++) {
    if (i == field) {
      start = (uint32_t)total;
    }
    total += mir_leaves(layouts, def->fields[i].ty).len;
  }
  uint8_t *all = MS_ARENA_NEW_ARRAY(&layouts->arena, uint8_t, total + 1);
  size_t pos = 0;
  for (uint32_t i = 0; i < def->nfields; i++) {
    const MsSpan fl = mir_leaves(layouts, def->fields[i].ty);
    if (fl.len > 0) {
      __builtin_memcpy(all + pos, fl.ptr, fl.len);
      pos += fl.len;
    }
  }
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, total + 1);
  uint32_t *alone = MS_ARENA_NEW_ARRAY(&layouts->arena, uint32_t, field_leaves.len + 1);
  (void)mir_mem_layout(ms_span_of(all, total), offsets);
  (void)mir_mem_layout(field_leaves, alone);
  for (uint32_t leaf = 0; leaf < field_leaves.len; leaf++) {
    if (offsets[start + leaf] - offsets[start] != alone[leaf]) {
      return false;
    }
  }
  return true;
}

static bool reads_only_fields(const MirBlockData *block, uint32_t at, uint32_t uses) {
  const MirValue loaded = block->insts.ptr[at].res;
  uint32_t found = 0;
  bool changed = false;
  for (uint32_t i = at + 1; i < block->insts.len && found < uses; i++) {
    const MirInst *inst = &block->insts.ptr[i];
    if (opt_inst_uses(inst, loaded)) {
      if (changed || inst->op != MOP_TypeGet || inst->nargs != 1 || inst->imm.tag != MI_FIELD) {
        return false;
      }
      found++;
    } else {
      changed |= may_change_memory(inst);
    }
  }
  return found == uses;
}

static bool rewrite_fieldload_block(MirModule *m, MirFunc *f, MirLayouts *layouts, const uint32_t *use_counts,
                                    uint32_t bi) {
  bool changed = false;
  MirBlockData *block = &f->blocks.ptr[bi];
  for (uint32_t at = 0; at < block->insts.len; at++) {
    const MirInst load = block->insts.ptr[at];
    if (load.op != MOP_Load || load.nargs != 1 || load.res == MIR_NONE || load.imm.tag != MI_TY ||
        use_counts[load.res] == 0) {
      continue;
    }
    const MirTyData *data = mir_ty_data(m, f->values.ptr[load.res]);
    if (data->kind != MK_TYPE || m->type_defs.ptr[data->id].indirect ||
        !reads_only_fields(block, at, use_counts[load.res])) {
      continue;
    }
    bool lies = true;
    for (uint32_t i = at + 1; i < block->insts.len && lies; i++) {
      const MirInst *get = &block->insts.ptr[i];
      lies = get->op != MOP_TypeGet || get->args[0] != load.res || field_lies_alone(layouts, get->imm.a, get->imm.b);
    }
    if (!lies) {
      continue;
    }
    for (uint32_t i = at + 1; i < block->insts.len; i++) {
      MirInst *get = &block->insts.ptr[i];
      if (get->op != MOP_TypeGet || get->args[0] != load.res) {
        continue;
      }
      const MirValue address = mir_new_value(f, MIR_PTR);
      const MirTy field_ty = f->values.ptr[get->res];
      const MirInst field = opt_inst_make(m, MOP_PtrField, &load.args[0], 1, get->imm, address, get->loc);
      *get = opt_inst_make(m, MOP_Load, &address, 1, mir_imm_ty(field_ty), get->res, get->loc);
      mir_block_insert(block, i, &field);
      i++;
    }
    changed = true;
  }
  return changed;
}

bool opt_fieldload(MirModule *m) {
  bool changed = false, ready = false;
  MirLayouts layouts;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    if (!opt_func_has_op(f, MOP_Load)) {
      continue;
    }
    if (!ready) {
      mir_layouts_init(&layouts, m);
      ready = true;
    }
    MsArena arena = ms_arena_new();
    const uint32_t *uses = mir_use_counts(&arena, f);
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      changed |= rewrite_fieldload_block(m, f, &layouts, uses, bi);
    }
    ms_arena_free(&arena);
  }
  if (ready) {
    mir_layouts_free(&layouts);
  }
  return changed;
}

/* ---- opt_exit_drops ---- */

static bool is_exit_tail(uint8_t op) {
  return op == MOP_Drop || op == MOP_DropIf || op == MOP_Take || op == MOP_IConst || op == MOP_BConst ||
         op == MOP_VoidConst;
}

typedef struct ExitPath {
  uint32_t block, start;
  bool *plain;
} ExitPath;

static bool exits_process(const MirFunc *f, const MirBlockData *b) {
  if (b->term.kind == MT_RET) {
    return true;
  }
  if (b->term.kind != MT_BR) {
    return false;
  }
  const MirBlockData *c = &f->blocks.ptr[b->term.a.block];
  if (c->term.kind != MT_RET) {
    return false;
  }
  for (uint32_t i = 0; i < c->insts.len; i++) {
    if (!is_exit_tail(c->insts.ptr[i].op)) {
      return false;
    }
  }
  return true;
}

static uint32_t plan_paths(MsArena *arena, const MirModule *m, const MirFunc *f, ExitPath **out) {
  ExitPath *paths = MS_ARENA_NEW_ARRAY(arena, ExitPath, f->blocks.len + 1);
  uint32_t count = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    if (!exits_process(f, b)) {
      continue;
    }
    uint32_t start = (uint32_t)b->insts.len;
    while (start > 0 && is_exit_tail(b->insts.ptr[start - 1].op)) {
      start--;
    }
    bool *plain = MS_ARENA_NEW_ARRAY(arena, bool, (b->insts.len - start) + 1);
    bool any = false;
    for (uint32_t i = start; i < b->insts.len; i++) {
      const MirInst *inst = &b->insts.ptr[i];
      plain[i - start] = inst->op == MOP_Drop && mir_drops_plain_memory(m, f->values.ptr[inst->args[0]]);
      any |= plain[i - start];
    }
    if (any) {
      paths[count++] = (ExitPath){bi, start, plain};
    }
  }
  *out = paths;
  return count;
}

static void gate_path(MirModule *m, MirFunc *f, const ExitPath *path, uint32_t gate) {
  MirBlockData *b = &f->blocks.ptr[path->block];
  const uint32_t len = (uint32_t)b->insts.len;
  const MirLoc loc = b->insts.ptr[path->start].loc;
  MirInstList out = {0};
  for (uint32_t i = 0; i < path->start; i++) {
    mir_inst_list_push(&out, b->insts.ptr[i]);
  }
  const MirValue flag = mir_new_value(f, MIR_BOOL);
  mir_inst_list_push(&out, mir_inst(MOP_CallRt, mir_imm_ext(gate), flag, loc, mir_args_copy(m, NULL, 0), 0));
  for (uint32_t i = path->start; i < len; i++) {
    MirInst inst = b->insts.ptr[i];
    if (path->plain[i - path->start]) {
      const MirValue args[2] = {flag, inst.args[0]};
      inst.op = MOP_DropIf;
      inst.args = mir_args_copy(m, args, 2);
      inst.nargs = 2;
    }
    mir_inst_list_push(&out, inst);
  }
  mir_block_set_insts(b, &out);
}

static bool gate_returns(MirModule *m, uint32_t fid, uint32_t *gate) {
  MsArena arena = ms_arena_new();
  ExitPath *paths = NULL;
  const uint32_t count = plan_paths(&arena, m, &m->funcs.ptr[fid], &paths);
  if (count > 0 && *gate == MIR_NONE) {
    *gate = mir_extern_get(m, ms_span_of_text("msrt_exit_frees"), NULL, 0, MIR_BOOL, true, MR_NONE);
  }
  for (uint32_t k = 0; k < count; k++) {
    gate_path(m, &m->funcs.ptr[fid], &paths[k], *gate);
  }
  ms_arena_free(&arena);
  return count > 0;
}

bool opt_exit_drops(MirModule *m) {
  if (m->entry == MIR_NONE) {
    return false;
  }
  MsArena scratch = ms_arena_new();
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  uint32_t *ncalls = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, (size_t)nfuncs + 1);
  uint32_t *caller = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, (size_t)nfuncs + 1);
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
        if (inst->op == MOP_Call && inst->imm.tag == MI_FUNC) {
          ncalls[inst->imm.a]++;
          caller[inst->imm.a] = fi;
        }
      }
    }
  }
  uint32_t gate = MIR_NONE;
  bool changed = false;
  const uint32_t entry = m->entry;
  if (ncalls[entry] == 0) {
    changed |= gate_returns(m, entry, &gate);
  }
  for (uint32_t gi = 0; gi < nfuncs; gi++) {
    if (gi != entry && mir_name_is(m, m->funcs.ptr[gi].name, "main") && ncalls[gi] == 1 && caller[gi] == entry) {
      changed |= gate_returns(m, gi, &gate);
    }
  }
  ms_arena_free(&scratch);
  return changed;
}
