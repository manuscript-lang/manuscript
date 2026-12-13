/* compiler/hir/hir_verify.c: structural HIR verifier and human-readable HIR printer. */
#include "compiler/hir/hir.h"

static bool check_local(const HirFunc *fn, HirLocal l, MsStrBuild *err, const char *ctx) {
  if (l < fn->locals.len) return true;
  if (err != NULL) ms_strbuild_printf(err, "hir verify: invalid local %u in %s\n", l, ctx);
  return false;
}

static bool check_place(const HirFunc *fn, HirPlaceId p, bool allow_none, MsStrBuild *err, const char *ctx) {
  if (p == HIR_NO_PLACE) {
    if (allow_none) return true;
    if (err != NULL) ms_strbuild_printf(err, "hir verify: missing place in %s\n", ctx);
    return false;
  }
  if (p < fn->places.len) return true;
  if (err != NULL) ms_strbuild_printf(err, "hir verify: invalid place %u in %s\n", p, ctx);
  return false;
}

static bool check_block(const HirFunc *fn, HirBlock bb, bool allow_none, MsStrBuild *err, const char *ctx) {
  if (bb == HIR_NO_BLOCK) {
    if (allow_none) return true;
    if (err != NULL) ms_strbuild_printf(err, "hir verify: missing block in %s\n", ctx);
    return false;
  }
  if (bb < fn->blocks.len) return true;
  if (err != NULL) ms_strbuild_printf(err, "hir verify: invalid block bb%u in %s\n", bb, ctx);
  return false;
}

bool ms_hir_verify_func(const HirFunc *fn, MsStrBuild *err) {
  if (fn == NULL || fn->blocks.len == 0) {
    if (err != NULL) ms_strbuild_append_text(err, "hir verify: function has no entry block\n");
    return false;
  }
  if (fn->nparams > fn->locals.len) {
    if (err != NULL) ms_strbuild_append_text(err, "hir verify: nparams exceeds locals.len\n");
    return false;
  }
  for (size_t i = 0; i < fn->places.len; i++) {
    const HirPlace p = fn->places.ptr[i];
    if (!check_local(fn, p.root, err, "place.root")) return false;
    if ((size_t)p.proj_at + p.proj_len > fn->projs.len) {
      if (err != NULL) ms_strbuild_printf(err, "hir verify: place %zu projection slice out of range\n", i);
      return false;
    }
    for (uint32_t k = 0; k < p.proj_len; k++) {
      const HirProj pr = fn->projs.ptr[p.proj_at + k];
      if (pr.kind == HP_INDEX && !check_local(fn, pr.idx, err, "place.index")) return false;
    }
  }
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt *st = &bb->stmts.ptr[si];
      switch ((HirStmtKind)st->kind) {
      case HS_ASSIGN:
        if (!check_place(fn, st->dst, false, err, "assign.dst")) return false;
        if (!check_place(fn, st->rvalue.a.place, true, err, "assign.a")) return false;
        if (!check_place(fn, st->rvalue.b.place, true, err, "assign.b")) return false;
        for (uint32_t a = 0; a < st->rvalue.nargs; a++) {
          if (!check_place(fn, st->rvalue.args[a].place, true, err, "assign.arg")) return false;
        }
        break;
      case HS_STORAGE_LIVE:
      case HS_STORAGE_DEAD:
      case HS_SET_FLAG:
        if (!check_local(fn, st->local, err, "storage/flag")) return false;
        break;
      case HS_DROP:
      case HS_CLOSE:
        if (!check_place(fn, st->dst, false, err, "drop/close")) return false;
        if (st->local != HIR_NO_LOCAL && !check_local(fn, st->local, err, "drop/close.flag")) return false;
        break;
      case HS_NOP:
        break;
      }
    }
    const HirTerm *t = &bb->term;
    switch ((HirTermKind)t->kind) {
    case HT_UNSET:
      if (err != NULL) ms_strbuild_printf(err, "hir verify: bb%zu has unset terminator\n", bi);
      return false;
    case HT_GOTO:
      if (!check_block(fn, t->target, false, err, "goto")) return false;
      break;
    case HT_BRANCH:
      if (!check_block(fn, t->target, false, err, "branch.then")) return false;
      if (!check_block(fn, t->alt, false, err, "branch.else")) return false;
      if (!check_place(fn, t->value.place, true, err, "branch.cond")) return false;
      break;
    case HT_SWITCH:
      if (!check_block(fn, t->target, false, err, "switch.default")) return false;
      if (!check_place(fn, t->value.place, true, err, "switch.discr")) return false;
      for (uint32_t a = 0; a < t->narms; a++) {
        if (!check_block(fn, t->arms[a].target, false, err, "switch.arm")) return false;
      }
      break;
    case HT_CALL:
      if (!check_block(fn, t->target, false, err, "call.next")) return false;
      if (!check_block(fn, t->alt, true, err, "call.unwind")) return false;
      if (!check_place(fn, t->dst, true, err, "call.dst")) return false;
      if (!check_place(fn, t->value.place, true, err, "call.callee")) return false;
      for (uint32_t a = 0; a < t->nargs; a++) {
        if (!check_place(fn, t->args[a].place, true, err, "call.arg")) return false;
      }
      break;
    case HT_RETURN:
      if (!check_place(fn, t->value.place, true, err, "return.value")) return false;
      break;
    case HT_FAULT:
    case HT_UNREACHABLE:
      break;
    }
  }
  return true;
}

bool ms_hir_verify_program(const HirProgram *hir, MsStrBuild *err) {
  if (hir == NULL) return true;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (!ms_hir_verify_func(&hir->funcs.ptr[i], err)) return false;
  }
  return true;
}

static void print_place(const HirFunc *fn, HirPlaceId pid, MsStrBuild *out) {
  if (pid == HIR_NO_PLACE) { ms_strbuild_append_text(out, "_"); return; }
  const HirPlace p = fn->places.ptr[pid];
  ms_strbuild_printf(out, "l%u", p.root);
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = fn->projs.ptr[p.proj_at + k];
    if (pr.kind == HP_FIELD) ms_strbuild_printf(out, ".%u", pr.idx);
    else if (pr.kind == HP_CASE) ms_strbuild_printf(out, "@%u", pr.idx);
    else if (pr.kind == HP_INDEX) ms_strbuild_printf(out, "[l%u]", pr.idx);
    else if (pr.kind == HP_CONST_INDEX) ms_strbuild_printf(out, "[%u]", pr.idx);
    else if (pr.kind == HP_DEREF) ms_strbuild_append_text(out, ".*");
  }
}

static void print_op(const HirFunc *fn, HirOperand op, MsStrBuild *out) {
  static const char *const modes[] = {"copy ", "", "move ", "clone "};
  ms_strbuild_append_text(out, modes[op.mode < 4 ? op.mode : 1]);
  print_place(fn, op.place, out);
}

void ms_hir_print_func(const HirFunc *fn, const MsNames *names, MsStrBuild *out) {
  const MsSpan nm = fn->name != 0 && names != NULL ? ms_names_span(names, fn->name) : ms_span_of_text("<anon>");
  ms_strbuild_printf(out, "hir fn #%u %.*s (params=%u, locals=%zu, blocks=%zu):\n",
                     fn->id, (int)nm.len, (const char *)nm.ptr, fn->nparams, fn->locals.len, fn->blocks.len);
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const HirBlockData *bb = &fn->blocks.ptr[bi];
    ms_strbuild_printf(out, "  bb%zu:\n", bi);
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt *st = &bb->stmts.ptr[si];
      ms_strbuild_append_text(out, "    ");
      switch ((HirStmtKind)st->kind) {
      case HS_ASSIGN: {
        static const char *const rv_names[] = {
            "use", "const_int", "const_bool", "const_void", "const_text", "ref",
            "unary", "binary", "convert", "addr_of", "make_list", "make_map",
            "make_text", "make_closure", "probe", "tag", "len"};
        const char *rn = st->rvalue.kind < (sizeof rv_names / sizeof rv_names[0]) ? rv_names[st->rvalue.kind] : "rv";
        print_place(fn, st->dst, out);
        ms_strbuild_printf(out, " = %s(", rn);
        if (st->rvalue.a.place != HIR_NO_PLACE) print_op(fn, st->rvalue.a, out);
        if (st->rvalue.b.place != HIR_NO_PLACE) { ms_strbuild_append_text(out, ", "); print_op(fn, st->rvalue.b, out); }
        ms_strbuild_append_text(out, ")\n");
        break;
      }
      case HS_STORAGE_LIVE: ms_strbuild_printf(out, "live l%u\n", st->local); break;
      case HS_STORAGE_DEAD: ms_strbuild_printf(out, "dead l%u\n", st->local); break;
      case HS_DROP: ms_strbuild_append_text(out, "drop "); print_place(fn, st->dst, out); ms_strbuild_append_byte(out, '\n'); break;
      case HS_CLOSE: ms_strbuild_append_text(out, "close "); print_place(fn, st->dst, out); ms_strbuild_append_byte(out, '\n'); break;
      case HS_SET_FLAG: ms_strbuild_printf(out, "flag l%u = %d\n", st->local, st->flag_val ? 1 : 0); break;
      case HS_NOP: ms_strbuild_append_text(out, "nop\n"); break;
      }
    }
    const HirTerm *t = &bb->term;
    ms_strbuild_append_text(out, "    ");
    switch ((HirTermKind)t->kind) {
    case HT_UNSET: ms_strbuild_append_text(out, "<unset>\n"); break;
    case HT_GOTO: ms_strbuild_printf(out, "goto bb%u\n", t->target); break;
    case HT_BRANCH:
      ms_strbuild_append_text(out, "branch "); print_op(fn, t->value, out);
      ms_strbuild_printf(out, " ? bb%u : bb%u\n", t->target, t->alt);
      break;
    case HT_SWITCH:
      ms_strbuild_append_text(out, "switch "); print_op(fn, t->value, out);
      ms_strbuild_printf(out, " -> %u arms (default bb%u)\n", t->narms, t->target);
      break;
    case HT_CALL:
      print_place(fn, t->dst, out); ms_strbuild_append_text(out, " = call "); print_op(fn, t->value, out);
      ms_strbuild_printf(out, "(%u args) -> bb%u\n", t->nargs, t->target);
      break;
    case HT_RETURN:
      ms_strbuild_append_text(out, "return "); print_op(fn, t->value, out); ms_strbuild_append_byte(out, '\n');
      break;
    case HT_FAULT: ms_strbuild_append_text(out, "fault\n"); break;
    case HT_UNREACHABLE: ms_strbuild_append_text(out, "unreachable\n"); break;
    }
  }
}
