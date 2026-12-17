/* Check the roots of multi-unit code generation and stable generated frame names. */
#include <stdio.h>
#include "compiler/mir/mir_cgu.h"

static int failures = 0;

#define CHECK(cond)                                                                                          \
  do {                                                                                                       \
    if (!(cond)) {                                                                                           \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                         \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static uint32_t add(MirModule *m, uint32_t file, const char *name) {
  MirFunc f;
  mir_func_init(m, &f, mir_name(m, ms_span_of_text(name)), NULL, 0, MIR_VOID);
  f.loc.file = file;
  return mir_add_func(m, &f);
}

static void edge(MirModule *m, uint32_t a, uint32_t b, MirOp op) {
  const MirInst i = {.op = (uint8_t)op, .imm = mir_imm_func(b), .res = MIR_NONE, .loc = MIR_LOC_NONE};
  mir_inst_list_push(&m->funcs.ptr[a].blocks.ptr[0].insts, i);
}

int main(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t a = mir_add_file(&m, ms_span_of_text("a.ms"));
  const uint32_t b = mir_add_file(&m, ms_span_of_text("b.ms"));
  const uint32_t c = mir_add_file(&m, ms_span_of_text("dead.ms"));
  m.entry = add(&m, a, "start");
  const uint32_t fn = add(&m, b, "callee");
  const uint32_t address = add(&m, b, "address");
  const uint32_t exported = add(&m, a, "exported");
  m.funcs.ptr[exported].linkage = ML_EXPORT;
  const uint32_t callback = add(&m, b, "callback");
  const uint32_t helper = add(&m, MIR_NONE, "ms.glue.mir.123.drop");
  m.funcs.ptr[helper].glue = true;
  m.funcs.ptr[fn].display = mir_name(&m, ms_span_of_text("original"));
  const uint32_t dead = add(&m, c, "dead");
  edge(&m, m.entry, fn, MOP_Call);
  edge(&m, fn, address, MOP_StaticAddr);
  edge(&m, callback, helper, MOP_Call);
  edge(&m, dead, dead, MOP_Call);
  MirData data = {0};
  MirReloc r = {.to = {.kind = MREF_FUNC, .index = callback}};
  mir_data_sym_list_push(&data.syms, (MirDataSym){.relocs = &r, .nrelocs = 1});
  MirTableInfo info;
  mir_name_symbols(&m);
  mir_table_info(&m.arena, &m, &info);
  CHECK(ms_span_is_text(info.display[helper], "ms.glue.drop"));
  CHECK(ms_span_is_text(info.display[m.entry], "start"));
  CHECK(ms_span_is_text(info.display[fn], "original"));
  for (int llvm = 0; llvm < 2; llvm++) {
    MirCguPlan plan = {0};
    mir_cgu_plan_build(&m, &data, &info, false, llvm != 0, &plan);
    bool seen[8] = {0}; /* Seven live functions and one unreachable cycle. */
    CHECK(plan.multi && plan.ncgus == 4);
    for (uint32_t u = 0; u < plan.ncgus; u++) {
      const MirCgu *cg = &plan.cgus[u];
      CHECK(!ms_span_is_text(cg->tag, "dead.ms"));
      for (uint32_t i = 0; i < cg->nfuncs; i++) {
        CHECK(cg->funcs[i] <= dead);
        if (cg->funcs[i] > dead) continue;
        CHECK(!seen[cg->funcs[i]]);
        seen[cg->funcs[i]] = true;
      }
    }
    for (uint32_t i = 0; i < dead; i++) CHECK(seen[i]);
    CHECK(!seen[dead]);
    mir_cgu_plan_free(&plan);
  }
  mir_data_sym_list_free(&data.syms);
  mir_module_free(&m);
  return failures != 0;
}
