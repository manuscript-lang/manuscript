/* Unit tests for opt_leafinline: what it copies, what it leaves as a call, and the scope a copy gets. */
#include <stdio.h>

#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_verify.h"
#include "compiler/opt/opt_internal.h"

static int failures = 0;

#define CHECK(cond)                                                                                          \
  do {                                                                                                       \
    if (!(cond)) {                                                                                           \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                         \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static bool verifies(const MirModule *m) {
  MirVerifyErrors errs = {0};
  const bool ok = mir_verify_module(m, false, &errs);
  mir_verify_errors_free(&errs);
  return ok;
}

static uint32_t calls_in(const MirModule *m, uint32_t func) {
  uint32_t count = 0;
  const MirFunc *f = &m->funcs.ptr[func];
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) count += f->blocks.ptr[b].insts.ptr[i].op == MOP_Call;
  }
  return count;
}

static const MirParam int_param = {MIR_INT, MM_BORROW};

/* `fn name(x) { return x + 1 }`, written on `line` of file 0; `kind` and a self-loop make it not a leaf. */
static uint32_t add_one(MirModule *m, const char *name, uint32_t line, MirFuncKind kind, bool loops) {
  MirBuilder b;
  MirValue x;
  mir_b_init(&b, m, mir_name(m, ms_span_of_text(name)), &int_param, 1, MIR_INT);
  mir_b_params(&b, &x, 1);
  b.func.loc = (MirLoc){0, line, 1, 0};
  b.func.kind = (uint8_t)kind;
  mir_b_set_loc(&b, (MirLoc){0, line, 5, 0});
  if (loops) {
    const MirBlock again = mir_b_new_block(&b), out = mir_b_new_block(&b);
    mir_b_jmp(&b, again);
    mir_b_switch_to(&b, again);
    mir_b_cond(&b, mir_b_icmp(&b, MCC_LT, x, mir_b_iconst(&b, 0)), again, out);
    mir_b_switch_to(&b, out);
  }
  mir_b_ret(&b, mir_b_binop(&b, MOP_IAdd, x, mir_b_iconst(&b, 1)));
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  return id;
}

/* `fn twice(x) { return callee(callee(x)) }`, the calls on lines 20 and 21. */
static uint32_t add_caller(MirModule *m, uint32_t callee) {
  MirBuilder b;
  MirValue x;
  mir_b_init(&b, m, mir_name(m, ms_span_of_text("twice")), &int_param, 1, MIR_INT);
  mir_b_params(&b, &x, 1);
  b.func.loc = (MirLoc){0, 19, 1, 0};
  mir_b_set_loc(&b, (MirLoc){0, 20, 5, 0});
  const MirValue first = mir_b_call1(&b, callee, x);
  mir_b_set_loc(&b, (MirLoc){0, 21, 5, 0});
  mir_b_ret(&b, mir_b_call1(&b, callee, first));
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  return id;
}

static void test_copies_a_leaf_with_its_scope(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t leaf = add_one(&m, "leaf", 3, MFK_NORMAL, false), caller = add_caller(&m, leaf);
  CHECK(verifies(&m));
  CHECK(!opt_leafinline(&m)); /* a back end that inlines keeps the calls */
  CHECK(calls_in(&m, caller) == 2);
  m.inline_leaves = true;
  CHECK(opt_leafinline(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, caller) == 0);
  const MirFunc *f = &m.funcs.ptr[caller];
  CHECK(f->scopes.len == 2);
  if (f->scopes.len == 2) {
    CHECK(f->scopes.ptr[0].parent == 0 && f->scopes.ptr[0].call_line == 20);
    CHECK(f->scopes.ptr[1].parent == 0 && f->scopes.ptr[1].call_line == 21);
    CHECK(f->scopes.ptr[0].name == m.funcs.ptr[leaf].name);
  }
  /* Every copied instruction keeps the callee's line and names its copy's scope. */
  uint32_t copied = 0;
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirLoc loc = f->blocks.ptr[b].insts.ptr[i].loc;
      if (loc.scope == 0) continue;
      CHECK(loc.line == 3 && loc.scope <= 2);
      copied++;
    }
  }
  CHECK(copied == 4); /* `iconst` and `iadd`, twice */
  mir_module_free(&m);
}

static void test_leaves_other_bodies_as_calls(void) {
  static const struct { const char *name; MirFuncKind kind; bool loops; } cases[] = {
      {"closure", MFK_CLOSURE, false}, {"looping", MFK_NORMAL, true}};
  for (size_t at = 0; at < sizeof cases / sizeof cases[0]; at++) {
    MirModule m;
    mir_module_init(&m);
    m.inline_leaves = true;
    const uint32_t callee = add_one(&m, cases[at].name, 3, cases[at].kind, cases[at].loops), caller = add_caller(&m, callee);
    CHECK(!opt_leafinline(&m));
    CHECK(calls_in(&m, caller) == 2);
    mir_module_free(&m);
  }
  /* A function that calls is not a leaf, but the leaf it calls is copied into it. */
  MirModule m;
  mir_module_init(&m);
  m.inline_leaves = true;
  const uint32_t leaf = add_one(&m, "leaf", 3, MFK_NORMAL, false), mid = add_caller(&m, leaf), top = add_caller(&m, mid);
  CHECK(opt_leafinline(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, mid) == 0 && calls_in(&m, top) == 2);
  mir_module_free(&m);
}

/* A compiler-made adapter (no source file) that calls only leaves is copied too, and adds no frame of its own: the
 * leaf's frames are called from the line of the call to the adapter. */
static void test_copies_an_adapter_around_a_leaf(void) {
  MirModule m;
  mir_module_init(&m);
  m.inline_leaves = true;
  const uint32_t leaf = add_one(&m, "leaf", 3, MFK_NORMAL, false), adapter = add_caller(&m, leaf);
  m.funcs.ptr[adapter].loc.file = MIR_NONE;
  const uint32_t top = add_caller(&m, adapter);
  CHECK(opt_leafinline(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, adapter) == 0 && calls_in(&m, top) == 0);
  const MirFunc *f = &m.funcs.ptr[top];
  CHECK(f->scopes.len == 4);
  for (size_t k = 0; k < f->scopes.len; k++) {
    CHECK(f->scopes.ptr[k].name == m.funcs.ptr[leaf].name && f->scopes.ptr[k].parent == 0);
    CHECK(f->scopes.ptr[k].call_line == (k < 2 ? 20u : 21u));
  }
  mir_module_free(&m);
}

int main(void) {
  test_copies_a_leaf_with_its_scope();
  test_leaves_other_bodies_as_calls();
  test_copies_an_adapter_around_a_leaf();
  return failures == 0 ? 0 : 1;
}
