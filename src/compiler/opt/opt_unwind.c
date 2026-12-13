/* opt_unwind.c: drops dead unwinding checks (`opt_unwind_sites`). */
#include "compiler/opt/opt_internal.h"

bool opt_unwind_sites(MirModule *m) {
  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, m);
  bool changed = false;
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    const bool *entry = mir_unwind_entries(&arena, m, parks, f);
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirInstList *insts = &f->blocks.ptr[bi].insts;
      MirUnwindState state = {.pending = entry[bi], .site = MIR_NONE};
      for (size_t k = 0; k < insts->len; k++) {
        const MirUnwindState before = state;
        if (!mir_unwind_step(m, parks, &insts->ptr[k], &state) || before.pending || before.faulted) continue;
        insts->ptr[k].op = MOP_Const;
        insts->ptr[k].imm = (MirImm){.tag = MI_BOOL, .a = 0};
        changed = true;
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}
