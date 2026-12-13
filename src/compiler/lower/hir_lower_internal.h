/* compiler/lower/hir_lower_internal.h: shared state and helpers for hir_lower.c and hir_lower_ops.c. */
#ifndef MS_COMPILER_LOWER_HIR_LOWER_INTERNAL_H
#define MS_COMPILER_LOWER_HIR_LOWER_INTERNAL_H

#include "compiler/hir/hir.h"
#include "compiler/lower/lower_internal.h"

typedef struct HirLowerCtx {
  Lower *cx;
  const MsFacts *facts;
  const LowerSubst *subst;
  const HirFunc *hfn;
  MirBuilder *b;
  MirValue *slots;
  MirVar *vars;
  MirTy *local_tys;
  MirBlock *mblocks;
  MsTy receiver_ty;
  MirTy receiver_mty;
} HirLowerCtx;

bool hl_ty_is_float(MirTy ty);
bool hl_ty_is_unsigned(const MirModule *m, MirTy ty);
bool hl_ty_is_int_or_bool(const MirModule *m, MirTy ty);
MirTy hl_local_mty(Lower *cx, const LowerSubst *subst, const HirLocalInfo *li, MirTy recv_mty);
MirTy hl_place_mty(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, HirPlaceId pid, MirTy recv_mty);

bool hl_conv_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, MsNode node);
MirValue hl_apply_conv(HirLowerCtx *hl, MsNode node, MirValue val, bool want_owned);

MirValue hl_place_addr(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty);
MirValue hl_load_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty);
MirValue hl_load_operand(HirLowerCtx *hl, HirOperand op, bool want_owned, MirTy *out_ty);
void hl_store_place(HirLowerCtx *hl, HirPlaceId pid, MirValue val);

bool hl_rvalue_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirStmt *s);
bool hl_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       MirTy recv_mty, const HirTerm *t);
bool hl_switch_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirTerm *t);

bool hl_literal_expr_supported(Lower *cx, const MsExpr *e, MirTy dst_ty);
MirValue hl_emit_literal_expr(HirLowerCtx *hl, const MsExpr *e, MirTy dst_ty);

MirValue hl_emit_rvalue(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty, MsNode ast);
bool hl_collection_ctor_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                                  MirTy recv_mty, const HirTerm *t, const MsCall *call, MirTy dst_ty);
MirValue hl_emit_collection_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
void hl_emit_unwind_check(HirLowerCtx *hl);
bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t);
bool hl_emit_switch(HirLowerCtx *hl, const HirTerm *t);

#endif
