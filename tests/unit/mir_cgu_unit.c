/* Check the roots of single- and multi-unit code generation and stable generated frame names. */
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

/* Two identical callbacks, each referencing its own unlocated helper in a cycle.
 * Changing discovery order must not swap either pair between library files. */
typedef enum Sites { NO_SITE, SAME_SITE, SAME_FILE, DIFFERENT_FILES } Sites;

static void generated_names(MsArena *arena, MsSpan result[4], bool reversed, Sites sites) {
  MirModule m;
  mir_module_init(&m);
  if (reversed) (void)mir_add_file(&m, ms_span_of_text("unrelated.ms"));
  uint32_t source[2];
  source[reversed ? 1 : 0] = mir_add_file(&m, ms_span_of_text(reversed ? "b.ms" : "a.ms"));
  source[reversed ? 0 : 1] = mir_add_file(&m, ms_span_of_text(reversed ? "a.ms" : "b.ms"));
  m.entry = add(&m, source[0], "entry");
  uint32_t ids[4];
  for (uint32_t i = 0; i < 2; i++) {
    const uint32_t k = reversed ? 1 - i : i;
    ids[k] = add(&m, MIR_NONE, i ? "default.23" : "default.94");
    ids[k + 2] = add(&m, MIR_NONE, i ? "ms.glue.mir.5.drop" : "ms.glue.mir.19.drop");
    m.funcs.ptr[ids[k + 2]].glue = true;
    edge(&m, ids[k], ids[k + 2], MOP_StaticAddr);
    edge(&m, ids[k + 2], ids[k], MOP_Call);
    edge(&m, m.entry, ids[k], MOP_Call);
    if (sites != NO_SITE) {
      MirInst *call = &m.funcs.ptr[m.entry].blocks.ptr[0].insts.ptr[i];
      call->loc = (MirLoc){.file = source[sites == DIFFERENT_FILES ? k : 0],
                           .line = sites == SAME_FILE ? 10 + k : 10, .col = 1};
    }
  }
  mir_name_symbols(&m);
  for (uint32_t i = 0; i < 4; i++) {
    result[i] = ms_arena_copy(arena, ms_names_span(&m.names, m.funcs.ptr[ids[i]].name));
    for (uint32_t j = 0; j < i; j++) CHECK(!ms_span_equal(result[i], result[j]));
  }
  mir_module_free(&m);
}

static void check_generated_names(void) {
  MsArena arena = ms_arena_new();
  MsSpan first[4], second[4];
  generated_names(&arena, first, false, DIFFERENT_FILES);
  generated_names(&arena, second, true, DIFFERENT_FILES);
  for (size_t i = 0; i < 4; i++) CHECK(ms_span_equal(first[i], second[i]));
  /* Preserve ordinary suffixes when the tie is local or no site can be recovered. */
  generated_names(&arena, first, false, NO_SITE);
  generated_names(&arena, second, false, SAME_SITE);
  for (size_t i = 0; i < 4; i++) CHECK(ms_span_equal(first[i], second[i]));
  generated_names(&arena, second, false, SAME_FILE);
  for (size_t i = 0; i < 4; i++) CHECK(ms_span_equal(first[i], second[i]));
  ms_arena_free(&arena);
}

int main(void) {
  check_generated_names();
  MirModule m;
  mir_module_init(&m);
  const uint32_t a = mir_add_file(&m, ms_span_of_text("a.ms"));
  const uint32_t b = mir_add_file(&m, ms_span_of_text("b.ms"));
  const uint32_t c = mir_add_file(&m, ms_span_of_text("dead.ms"));
  m.entry = add(&m, a, "start");
  const uint32_t dead = add(&m, c, "dead");
  const uint32_t fn = add(&m, b, "callee");
  const uint32_t address = add(&m, b, "address");
  const uint32_t exported = add(&m, a, "exported");
  m.funcs.ptr[exported].linkage = ML_EXPORT;
  const uint32_t callback = add(&m, b, "callback");
  const uint32_t helper = add(&m, MIR_NONE, "ms.glue.mir.123.drop");
  m.funcs.ptr[helper].glue = true;
  m.funcs.ptr[fn].display = mir_name(&m, ms_span_of_text("original"));
  edge(&m, m.entry, fn, MOP_Call);
  edge(&m, fn, address, MOP_StaticAddr);
  edge(&m, callback, helper, MOP_Call);
  edge(&m, dead, dead, MOP_Call);
  /* Removing a body must also remove its inlined scopes and reindex later frames. */
  mir_scope_list_push(&m.funcs.ptr[dead].scopes, (MirScope){.file = c});
  mir_scope_list_push(&m.funcs.ptr[fn].scopes, (MirScope){.file = b, .call_line = 42});
  MirData data = {0};
  MirReloc r = {.to = {.kind = MREF_FUNC, .index = callback}};
  mir_data_sym_list_push(&data.syms, (MirDataSym){.relocs = &r, .nrelocs = 1});
  MirTableInfo info;
  mir_name_symbols(&m);
  mir_table_info(&m.arena, &m, &info);
  CHECK(ms_span_is_text(info.display[helper], "ms.glue.drop"));
  CHECK(ms_span_is_text(info.display[m.entry], "start"));
  CHECK(ms_span_is_text(info.display[fn], "original"));
  for (int single = 0; single < 2; single++) for (int llvm = 0; llvm < 2; llvm++) {
    MirCguPlan plan = {0};
    mir_cgu_plan_build(&m, &data, &info, single != 0, llvm != 0, &plan);
    bool seen[7] = {0};
    CHECK(plan.multi == (single == 0));
    CHECK(plan.ncgus == (single ? 1u : 4u));
    if (single) {
      const MirCgu *cg = &plan.cgus[0];
      CHECK(cg->nfuncs == 6);
      CHECK(cg->tables.nscopes == 7 && cg->tables.first_body == 2);
      CHECK(cg->tables.scopes[0].call_line == 42);
      CHECK(cg->tables.scopes[2].name == m.funcs.ptr[fn].display);
      CHECK(ms_span_is_text(cg->tables.display[1], "original"));
    }
    for (uint32_t u = 0; u < plan.ncgus; u++) {
      const MirCgu *cg = &plan.cgus[u];
      CHECK(!ms_span_is_text(cg->tag, "dead.ms"));
      for (uint32_t i = 0; i < cg->nfuncs; i++) {
        CHECK(cg->funcs[i] < MS_COUNT_OF(seen));
        if (cg->funcs[i] >= MS_COUNT_OF(seen)) continue;
        CHECK(!seen[cg->funcs[i]]);
        seen[cg->funcs[i]] = true;
      }
    }
    for (uint32_t i = 0; i < MS_COUNT_OF(seen); i++) CHECK(seen[i] == (i != dead));
    mir_cgu_plan_free(&plan);
  }
  mir_data_sym_list_free(&data.syms);
  mir_module_free(&m);
  return failures != 0;
}
