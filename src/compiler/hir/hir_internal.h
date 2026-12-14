/* compiler/hir/hir_internal.h: internal helpers shared across hir_*.c translation units. */
#ifndef MS_COMPILER_HIR_HIR_INTERNAL_H
#define MS_COMPILER_HIR_HIR_INTERNAL_H

#include "compiler/hir/hir.h"

typedef enum HirPlaceState {
  HSTATE_UNINIT = 0,
  HSTATE_LIVE = 1,
  HSTATE_MOVED = 2,
  HSTATE_MAYBE = 3
} HirPlaceState;

typedef struct HirParkedClose {
  HirLocal owner;
  HirPlaceId place;
  HirLocal flag;
} HirParkedClose;
MS_LIST_DEFINE(HirParkedCloseList, hir_parked_close_list, HirParkedClose)

bool hir_ty_needs_drop(const MsCheckProgram *prog, MsTy ty);
uint32_t hir_term_succ_count(const HirTerm *t);
HirBlock hir_term_succ_at(const HirTerm *t, uint32_t i);
HirLocal hir_ensure_drop_flag(HirFunc *fn, HirLocal *flags, HirPlaceId pid, HirOwnStats *stats);
void hir_park_place(HirFunc *fn, HirPlaceId pid, HirParkedCloseList *parked, HirStmtList *out, MsPos pos, MsNode ast);
void hir_emit_partial_drops(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId pid, const uint8_t *st,
                            HirLocal *flags, uint32_t nplaces, HirParkedCloseList *parked, HirStmtList *out,
                            MsPos pos, MsNode ast, HirOwnStats *stats);
HirPlaceId hir_find_switch_arm_scrutinee(const MsCheckProgram *prog, const HirFunc *fn, HirBlock bi, uint32_t nplaces);

uint32_t hir_build_top_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module, MsNode node, MsName name,
                            MsParams params, MsTy ret, MsStmts body, uint8_t method_kind, bool is_test, MsPos pos);

#endif
