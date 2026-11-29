/* Internal state and matching entry point shared between opt_fuse.c and opt_fuse_match.c. */
#ifndef MS_COMPILER_OPT_OPT_FUSE_INTERNAL_H
#define MS_COMPILER_OPT_OPT_FUSE_INTERNAL_H

#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/opt/opt_pass.h"
#include "base/safe.h"

#define FUSE_MAX_ACC 16

typedef struct FuseDef {
  MirBlock block;
  uint32_t index; /* MIR_NONE for a block parameter */
} FuseDef;

/* Everything one fusion needs, found before anything is changed. */
typedef struct Fusion {
  MirBlock reader;   /* header R */
  MirBlock entry;    /* E: leaves the builder loop and enters R */
  MirBlock body0;    /* the reader's first body block */
  MirBlock exit;     /* X */
  MirBlock header;   /* builder loop header P */
  MirBlock pre;      /* the builder loop's only entry edge's source */
  MirBlock site;     /* the block with the push */
  uint32_t take_at;  /* indices of `take`, `list.push`, `put` in `site` */
  uint32_t push_at;
  uint32_t put_at;
  MirValue list, count, slot, element;
  uint32_t nacc;
  MirValue acc[FUSE_MAX_ACC]; /* R's parameters after the counter */
  MirValue init[FUSE_MAX_ACC];
  MirTy acc_ty[FUSE_MAX_ACC];
  bool elem_drops;
} Fusion;

typedef struct FuseCtx {
  const MirModule *m;
  const MirFunc *f;
  MsName pause_name;
  MsName resume_name;
  FuseDef *defs;
  uint32_t *uses;
  MirPreds preds;
  MirBlock *idom;
  MirBits owned;
  MirBits body;        /* the reader's body blocks: the ones that lead back to its header */
  MirBits leave;       /* the blocks the body leaves by: they never reach the header, and unwind only */
  MirBits loop;        /* the builder loop's blocks */
  MirBits exit_blocks; /* builder unwind-exit blocks holding `take S; drop` */
  MirBits loop_reads, loop_writes;
  MirBits body_reads, body_writes;
  bool loop_faults;
} FuseCtx;

static inline bool fuse_is_op(const MirInst *i, MirOp op) {
  return i->op == op;
}

static inline bool fuse_is_list_get(const MirInst *i) {
  return i->op == MOP_ListGet || i->op == MOP_ListGetNn || i->op == MOP_ListGetU;
}

static inline const MirInst *fuse_def_inst(const FuseCtx *c, MirValue v) {
  if (v == MIR_NONE || v >= c->f->values.len) {
    return NULL;
  }
  const FuseDef d = c->defs[v];
  return d.index == MIR_NONE ? NULL : &c->f->blocks.ptr[d.block].insts.ptr[d.index];
}

static inline bool fuse_exit_take(const FuseCtx *c, const Fusion *fu, const MirInst *take) {
  return fuse_is_op(take, MOP_Take) && take->args[0] == fu->slot &&
         mir_bits_test(&c->exit_blocks, c->defs[take->res].block);
}

bool opt_fuse_match(MsArena *arena, FuseCtx *c, MirBlock r, Fusion *fu);

#endif
