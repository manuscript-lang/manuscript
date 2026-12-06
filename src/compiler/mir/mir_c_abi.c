/* compiler/mir/mir_c_abi.c: see mir_c_abi.h. */
#include "compiler/mir/mir_c_abi.h"

#include "base/alloc.h"

MirCAbi mir_c_abi_host(void) {
#if defined(__APPLE__) && defined(__aarch64__)
  return MIR_CABI_APPLE_ARM64;
#elif defined(__aarch64__) || defined(_M_ARM64)
  return MIR_CABI_AAPCS64; /* Windows on arm64 too: it passes non-variadic structs as AAPCS64 does */
#elif defined(_WIN32)
  return MIR_CABI_WIN64;
#else
  return MIR_CABI_SYSV;
#endif
}

bool mir_is_c_struct(const MirModule *module, MirTy ty) {
  const MirTyData *data = mir_ty_data(module, ty);
  return data->kind == MK_TYPE && module->type_defs.ptr[data->id].c_struct;
}

/* Lays out `ty` from `*offset` (aligned to the type first) and writes its leaves' offsets from `offsets[*leaf]`. */
static MirMemLayout c_layout_at(MirLayouts *layouts, MirTy ty, uint32_t *offsets, uint32_t *leaf) {
  const MirModule *module = layouts->module;
  if (!mir_is_c_struct(module, ty)) {
    const MsSpan leaves = mir_leaves(layouts, ty);
    MirMemLayout layout = mir_mem_layout(leaves, offsets + *leaf);
    *leaf += (uint32_t)leaves.len;
    return layout;
  }
  const MirTypeDef *def = &module->type_defs.ptr[mir_ty_data(module, ty)->id];
  uint32_t size = 0, align = 1;
  for (uint32_t field = 0; field < def->nfields; field++) {
    const uint32_t first = *leaf;
    const MirMemLayout inner = c_layout_at(layouts, def->fields[field].ty, offsets, leaf);
    size = (size + inner.align - 1) / inner.align * inner.align;
    for (uint32_t at = first; at < *leaf; at++) {
      offsets[at] += size;
    }
    size += inner.size;
    align = inner.align > align ? inner.align : align;
  }
  return (MirMemLayout){.size = (size + align - 1) / align * align, .align = align};
}

MirMemLayout mir_c_layout(MirLayouts *layouts, MirTy ty, uint32_t *offsets) {
  uint32_t leaf = 0;
  return c_layout_at(layouts, ty, offsets, &leaf);
}

static bool float_leaf(MirLeaf leaf) {
  return leaf == MIR_LEAF_F64 || leaf == MIR_LEAF_F32;
}

/* The registers C still assigns while the arguments are classified in order, and those the operands passed in
 * registers have taken. They differ once C stops using a class (AAPCS64's NGRN = 8): the rest stay unused, and the back
 * end fills them so that stack operands land on the stack. */
typedef struct Regs {
  uint32_t ints, floats;
  uint32_t used_ints, used_floats;
} Regs;

static void take(Regs *regs, uint32_t ints, uint32_t floats) {
  regs->ints -= ints;
  regs->floats -= floats;
  regs->used_ints += ints;
  regs->used_floats += floats;
}

typedef struct Struct {
  MsSpan leaves;
  uint32_t *offsets; /* one per leaf, C layout; owned */
  MirMemLayout layout;
} Struct;

static void struct_of(MirLayouts *layouts, MirTy ty, Struct *out) {
  out->leaves = mir_leaves(layouts, ty);
  out->offsets = ms_alloc(sizeof(uint32_t) * (out->leaves.len + 1u));
  out->layout = mir_c_layout(layouts, ty, out->offsets);
}

static uint8_t int_part(uint32_t bytes) {
  return bytes <= 1 ? MIR_CPART_I8 : bytes <= 2 ? MIR_CPART_I16 : bytes <= 4 ? MIR_CPART_I32 : MIR_CPART_I64;
}

/* A struct that no longer fits the registers left goes whole to the stack, in eightbytes. */
static void to_memory(const Struct *s, MirCArg *arg) {
  arg->pass = MIR_CPASS_PARTS;
  arg->memory = true;
  arg->nparts = 0;
  for (uint32_t eight = 0; eight < (s->layout.size + 7) / 8; eight++) {
    arg->parts[arg->nparts++] = (MirCPart){MIR_CPART_I64, eight * 8};
  }
}

/* On Apple arm64 a stack argument takes only its own size at its natural alignment, so a spilled non-HFA struct splits
 * into `size / align` parts of `align` bytes. */
static void to_apple_memory(const Struct *s, MirCArg *arg) {
  const uint32_t align = s->layout.align > 0 ? s->layout.align : 1;
  const uint32_t count = s->layout.size / align;
  const uint8_t kind = int_part(align);
  arg->pass = MIR_CPASS_PARTS;
  arg->memory = true;
  arg->nparts = 0;
  for (uint32_t index = 0; index < count && arg->nparts < MIR_C_MAX_PARTS; index++) {
    arg->parts[arg->nparts++] = (MirCPart){kind, index * align};
  }
}

/* System V x86-64: up to two eightbytes, each INTEGER when any integer leaf falls in it, else SSE. */
static void sysv(const Struct *s, MirCArg *arg, Regs *regs, bool result) {
  const uint32_t count = (s->layout.size + 7) / 8;
  uint32_t ints = 0, floats = 0;
  for (uint32_t eight = 0; eight < count; eight++) {
    bool integer = false;
    uint32_t end = 0;
    uint32_t nfloat = 0;
    for (size_t at = 0; at < s->leaves.len; at++) {
      if (s->offsets[at] / 8 != eight) {
        continue;
      }
      integer = integer || !float_leaf(s->leaves.ptr[at]);
      nfloat += float_leaf(s->leaves.ptr[at]);
      const uint32_t leaf_end = s->offsets[at] + mir_leaf_size(s->leaves.ptr[at]) - eight * 8;
      end = leaf_end > end ? leaf_end : end;
    }
    MirCPart *part = &arg->parts[arg->nparts++];
    part->offset = eight * 8;
    if (integer) {
      part->kind = int_part(end);
      ints++;
    } else {
      part->kind = end <= 4 && nfloat == 1 ? MIR_CPART_F32 : MIR_CPART_F64;
      floats++;
    }
  }
  arg->pass = MIR_CPASS_PARTS;
  if (result) {
    return;
  }
  if (ints > regs->ints || floats > regs->floats) {
    to_memory(s, arg); /* later arguments still take the free registers */
    return;
  }
  take(regs, ints, floats);
}

/* AAPCS64: a homogeneous float aggregate of one to four members goes in float registers, another struct in one or two
 * integer registers. One that does not fit the registers left goes to the stack, and those registers stay unused. */
static void aapcs64(const Struct *s, MirCArg *arg, Regs *regs, bool result, bool apple) {
  bool hfa = s->leaves.len >= 1 && s->leaves.len <= 4 && float_leaf(s->leaves.ptr[0]);
  for (size_t at = 1; hfa && at < s->leaves.len; at++) {
    hfa = s->leaves.ptr[at] == s->leaves.ptr[0];
  }
  arg->pass = MIR_CPASS_PARTS;
  if (hfa) {
    const uint32_t count = (uint32_t)s->leaves.len;
    for (uint32_t at = 0; at < count; at++) {
      arg->parts[arg->nparts++] =
          (MirCPart){s->leaves.ptr[at] == MIR_LEAF_F32 ? MIR_CPART_F32 : MIR_CPART_F64, s->offsets[at]};
    }
    if (result) {
      return;
    }
    if (count > regs->floats) {
      regs->floats = 0;
      if (apple) {
        arg->memory = true; /* Apple packs the members at their own size, as the float parts place them */
      } else {
        to_memory(s, arg);
      }
      return;
    }
    take(regs, 0, count);
    return;
  }
  const uint32_t count = (s->layout.size + 7) / 8;
  for (uint32_t eight = 0; eight < count; eight++) {
    arg->parts[arg->nparts++] = (MirCPart){MIR_CPART_I64, eight * 8};
  }
  if (result) {
    return;
  }
  if (count > regs->ints) {
    regs->ints = 0;
    if (apple) {
      to_apple_memory(s, arg);
    } else {
      to_memory(s, arg);
    }
    return;
  }
  take(regs, count, 0);
}

/* Win64: a struct of 1, 2, 4 or 8 bytes passes as an integer of that size; any other by the address of a copy, or as
 * a result through a hidden pointer. */
static void win64(const Struct *s, MirCArg *arg, bool result) {
  const uint32_t size = s->layout.size;
  if (size == 1 || size == 2 || size == 4 || size == 8) {
    arg->pass = MIR_CPASS_PARTS;
    arg->parts[arg->nparts++] = (MirCPart){int_part(size), 0};
    return;
  }
  arg->pass = result ? MIR_CPASS_SRET : MIR_CPASS_ADDRESS;
}

static void classify_struct(MirLayouts *layouts, MirTy ty, MirCAbi abi, MirCArg *arg, Regs *regs, bool result) {
  Struct s;
  struct_of(layouts, ty, &s);
  *arg = (MirCArg){.size = s.layout.size, .align = s.layout.align};
  switch (abi) {
  case MIR_CABI_SYSV:
    sysv(&s, arg, regs, result);
    break;
  case MIR_CABI_AAPCS64:
  case MIR_CABI_APPLE_ARM64:
    aapcs64(&s, arg, regs, result, abi == MIR_CABI_APPLE_ARM64);
    break;
  case MIR_CABI_WIN64:
    win64(&s, arg, result);
    break;
  }
  ms_free(s.offsets);
}

/* A parameter that is not a struct takes one float register (a float) or one integer register (any other C value);
 * returns false when none is left, so it goes to the stack. */
static bool take_plain(MirLayouts *layouts, MirTy ty, Regs *regs) {
  const MsSpan leaves = mir_leaves(layouts, ty);
  uint32_t *left = ty != MIR_PTR && leaves.len == 1 && float_leaf(leaves.ptr[0]) ? &regs->floats : &regs->ints;
  if (*left == 0) {
    return false;
  }
  take(regs, left == &regs->ints, left == &regs->floats);
  return true;
}

bool mir_c_classify(MirLayouts *layouts, const MirExtern *def, MirCAbi abi, MirCSig *sig) {
  const MirModule *module = layouts->module;
  if (!def->c_abi) {
    return false;
  }
  bool any = mir_is_c_struct(module, def->ret);
  for (uint32_t param = 0; param < def->nparams && !any; param++) {
    any = mir_is_c_struct(module, def->params[param].ty);
  }
  if (!any) {
    return false;
  }
  const Regs all = abi == MIR_CABI_SYSV ? (Regs){6, 8, 0, 0} : (Regs){8, 8, 0, 0};
  Regs regs = all;
  sig->ret = (MirCArg){.pass = MIR_CPASS_PLAIN};
  sig->any_memory = false;
  if (mir_is_c_struct(module, def->ret)) {
    classify_struct(layouts, def->ret, abi, &sig->ret, &regs, true);
  }
  for (uint32_t param = 0; param < def->nparams; param++) {
    const MirTy ty = def->params[param].ty;
    MirCArg *arg = &sig->params[param];
    *arg = (MirCArg){.pass = MIR_CPASS_PLAIN};
    if (mir_is_c_struct(module, ty)) {
      classify_struct(layouts, ty, abi, arg, &regs, false);
    } else if (abi != MIR_CABI_WIN64) {
      arg->memory = !take_plain(layouts, ty, &regs); /* Win64 assigns registers by position: nothing moves */
    }
    sig->any_memory = sig->any_memory || arg->memory;
  }
  sig->free_ints = (uint8_t)(all.ints - regs.used_ints);
  sig->free_floats = (uint8_t)(all.floats - regs.used_floats);
  return true;
}

bool mir_c_sig(MirLayouts *layouts, const MirExtern *def, MirCSig *sig) {
  sig->params = ms_alloc(sizeof(MirCArg) * (def->nparams + 1u));
  if (!mir_c_classify(layouts, def, mir_c_abi_host(), sig)) {
    ms_free(sig->params);
    sig->params = NULL;
    return false;
  }
  return true;
}

void mir_c_sig_free(MirCSig *sig) {
  ms_free(sig->params);
  sig->params = NULL;
}

uint32_t mir_c_slot_bytes(MirLayouts *layouts, const MirExtern *def, uint32_t param) {
  MirCSig sig;
  if (!mir_c_sig(layouts, def, &sig)) {
    return 0;
  }
  const MirCArg *arg = param == UINT32_MAX ? &sig.ret : &sig.params[param];
  const uint32_t bytes = arg->pass == MIR_CPASS_PLAIN ? 0 : mir_c_area_bytes(arg);
  mir_c_sig_free(&sig);
  return bytes;
}

uint32_t mir_c_operand_order(const MirCSig *sig, uint32_t nparams, uint32_t *order) {
  uint32_t count = 0;
  for (uint32_t param = 0; param < nparams; param++) {
    if (!sig->params[param].memory) {
      order[count++] = param;
    }
  }
  if (!sig->any_memory) {
    return count;
  }
  order[count++] = MIR_C_FILLERS;
  for (uint32_t param = 0; param < nparams; param++) {
    if (sig->params[param].memory) {
      order[count++] = param;
    }
  }
  return count;
}

static bool plain_ok(MirLayouts *layouts, MirTy type) {
  return mir_ty_data(layouts->module, type)->kind == MK_VOID || type == MIR_PTR ||
         (mir_rt_direct(layouts->module, layouts, type) && mir_leaves(layouts, type).len == 1);
}

bool mir_c_plain_ok(MirLayouts *layouts, const MirExtern *def, const MirCSig *sig) {
  bool ok = sig->ret.pass != MIR_CPASS_PLAIN || plain_ok(layouts, def->ret);
  for (uint32_t param = 0; ok && param < def->nparams; param++) {
    ok = sig->params[param].pass != MIR_CPASS_PLAIN || plain_ok(layouts, def->params[param].ty);
  }
  return ok;
}
