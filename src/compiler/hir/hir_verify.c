/* compiler/hir/hir_verify.c: structural HIR verifier, place utilities, and ownership drop helpers. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"
#include "compiler/check/methods.h"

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
        if (!check_place(fn, st->dst, false, err, "drop")) return false;
        if (st->local != HIR_NO_LOCAL && !check_local(fn, st->local, err, "drop.flag")) return false;
        break;
      case HS_RELEASE_BOX:
        if (!check_place(fn, st->dst, false, err, "release_box")) return false;
        if (st->local != HIR_NO_LOCAL && !check_local(fn, st->local, err, "release_box.flag")) return false;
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
    else if (pr.kind == HP_SET_FIELD) ms_strbuild_printf(out, ".#%u", pr.idx);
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
      case HS_RELEASE_BOX: ms_strbuild_append_text(out, "release_box "); print_place(fn, st->dst, out); ms_strbuild_printf(out, " c%u\n", st->rvalue.ref_id); break;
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
    case HT_UNREACHABLE: ms_strbuild_append_text(out, "unreachable\n"); break;
    }
  }
}

HirPlaceId hir_place_intern(HirFunc *fn, HirLocal root, const HirProj *projs, uint32_t proj_len, MsTy ty) {
  if (root < fn->locals.len) {
    if (proj_len == 0) {
      const uint32_t r1 = fn->locals.ptr[root].root_place1;
      if (r1 != 0) {
        const HirPlaceId id = r1 - 1;
        if (fn->places.ptr[id].ty == MS_TY_NONE && ty != MS_TY_NONE) fn->places.ptr[id].ty = ty;
        return id;
      }
      const HirPlaceId id = (HirPlaceId)fn->places.len;
      hir_place_list_push(&fn->places, (HirPlace){.root = root, .ty = ty});
      fn->locals.ptr[root].root_place1 = id + 1;
      return id;
    }
    for (uint32_t p1 = fn->locals.ptr[root].first_proj1; p1 != 0;) {
      const HirPlace p = fn->places.ptr[p1 - 1];
      if (p.proj_len == proj_len) {
        bool eq = true;
        for (uint32_t k = 0; k < proj_len && eq; k++) {
          const HirProj e = fn->projs.ptr[p.proj_at + k];
          eq = e.kind == projs[k].kind && e.idx == projs[k].idx;
        }
        if (eq) {
          if (fn->places.ptr[p1 - 1].ty == MS_TY_NONE && ty != MS_TY_NONE) fn->places.ptr[p1 - 1].ty = ty;
          return p1 - 1;
        }
      }
      p1 = p.next_proj1;
    }
    const uint32_t at = (uint32_t)fn->projs.len;
    for (uint32_t k = 0; k < proj_len; k++) hir_proj_list_push(&fn->projs, projs[k]);
    const HirPlaceId id = (HirPlaceId)fn->places.len;
    hir_place_list_push(&fn->places, (HirPlace){.root = root,
                                                .proj_at = at,
                                                .proj_len = proj_len,
                                                .next_proj1 = fn->locals.ptr[root].first_proj1,
                                                .ty = ty});
    fn->locals.ptr[root].first_proj1 = id + 1;
    return id;
  }
  const uint32_t at = (uint32_t)fn->projs.len;
  for (uint32_t k = 0; k < proj_len; k++) hir_proj_list_push(&fn->projs, projs[k]);
  const HirPlaceId id = (HirPlaceId)fn->places.len;
  hir_place_list_push(&fn->places, (HirPlace){.root = root, .proj_at = at, .proj_len = proj_len, .ty = ty});
  return id;
}

bool hir_place_overlaps(const HirFunc *fn, HirPlaceId aid, HirPlaceId bid) {
  if (aid == HIR_NO_PLACE || bid == HIR_NO_PLACE) return false;
  const HirPlace a = fn->places.ptr[aid], b = fn->places.ptr[bid];
  if (a.root != b.root) return false;
  const uint32_t n = a.proj_len < b.proj_len ? a.proj_len : b.proj_len;
  for (uint32_t i = 0; i < n; i++) {
    const HirProj pa = fn->projs.ptr[a.proj_at + i], pb = fn->projs.ptr[b.proj_at + i];
    if (pa.kind == HP_INDEX || pb.kind == HP_INDEX) continue;
    if (pa.kind != pb.kind || pa.idx != pb.idx) return false;
  }
  return true;
}

bool hir_place_is_strict_ancestor(const HirFunc *fn, HirPlaceId anc, HirPlaceId desc) {
  if (anc == HIR_NO_PLACE || desc == HIR_NO_PLACE || anc == desc) return false;
  const HirPlace a = fn->places.ptr[anc], d = fn->places.ptr[desc];
  if (a.root != d.root || a.proj_len >= d.proj_len) return false;
  for (uint32_t i = 0; i < a.proj_len; i++) {
    const HirProj pa = fn->projs.ptr[a.proj_at + i], pd = fn->projs.ptr[d.proj_at + i];
    if (pa.kind != pd.kind || pa.idx != pd.idx) return false;
  }
  return true;
}

typedef struct CleanupProbe {
  const MsCheckProgram *prog;
  const MsDef *def;
  bool found;
} CleanupProbe;

static void cleanup_method_visit(void *ctx, const MsMethodEntry *e) {
  CleanupProbe *p = ctx;
  if (!p->found && ms_check_def_of(p->prog, e->receiver) == p->def) p->found = true;
}

static bool def_has_cleanup_method(const MsCheckProgram *prog, const MsDef *def, MsTy ty) {
  if (def == NULL) return false;
  const uint32_t head = ms_check_method_head(prog, ty);
  CleanupProbe probe = {.prog = prog, .def = def, .found = false};
  MsName nm = MS_NAME_EMPTY;
  if (ms_names_find(prog->names, ms_span_of_text("drop"), &nm)) {
    ms_check_head_methods(prog, nm, head, false, cleanup_method_visit, &probe);
    if (probe.found) return true;
  }
  if (ms_names_find(prog->names, ms_span_of_text("close"), &nm)) {
    ms_check_head_methods(prog, nm, head, false, cleanup_method_visit, &probe);
    if (probe.found) return true;
  }
  return false;
}

static bool ty_needs_drop_depth(const MsCheckProgram *prog, MsTy ty, uint32_t depth);
static bool field_needs_drop(const MsCheckProgram *p, MsTy ty, const MsDef *def, MsTy raw, const MsTypeRef *tr, uint32_t d) {
  const MsTy fty = ms_check_part_type((MsCheckProgram *)(uintptr_t)p, ty, def, raw);
  return tr != NULL && tr->is_ref ? ms_ty_kind(&p->types, ms_ty_unref(&p->types, fty)) == MS_TY_CONTRACT : ty_needs_drop_depth(p, fty, d + 1);
}
static bool ty_needs_drop_depth(const MsCheckProgram *prog, MsTy ty, uint32_t depth) {
  if (prog == NULL || ty == MS_TY_NONE) return false;
  const MsTyTable *t = &prog->types;
  const MsTyKind k = ms_ty_kind(t, ty);
  if (k == MS_TY_PRIMITIVE) {
    const MsBuiltin b = ms_ty_builtin(t, ty);
    return b == MS_BUILTIN_String || b == MS_BUILTIN_Bytes;
  }
  if (k == MS_TY_INVALID || ms_ty_is_plain_scalar(t, ty)) return false;
  if (ms_ty_is(t, ty, MS_BUILTIN_Ref) || ms_ty_is(t, ty, MS_BUILTIN_Ptr) || ms_ty_is(t, ty, MS_BUILTIN_ConstPtr) || ms_ty_is(t, ty, MS_BUILTIN_Simd)) return false;
  if (depth > 8) return true;
  if (ms_ty_is(t, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(t, ty) > 0) return ty_needs_drop_depth(prog, ms_ty_args(t, ty)[0], depth + 1);
  if (k == MS_TY_ALTERNATIVE || k == MS_TY_TYPE) {
    const MsDef *def = ms_check_def_of(prog, ty);
    if (def != NULL && (k == MS_TY_ALTERNATIVE || ms_ty_builtin(t, ty) == MS_BUILTIN_NONE || def->fields.len > 0)) {
      if (def_has_cleanup_method(prog, def, ty)) return true;
      const MsDecl *decl = prog->symbols.ptr[def->symbol].decl;
      if (k == MS_TY_ALTERNATIVE) {
        for (size_t i = 0; i < def->cases.len; i++) {
          const MsCase *ac = decl != NULL && decl->kind == MS_D_ENUM && i < decl->u.enumeration.cases.len ? decl->u.enumeration.cases.ptr[i] : NULL;
          for (size_t f = 0; f < def->cases.ptr[i].fields.len; f++)
            if (field_needs_drop(prog, ty, def, def->cases.ptr[i].fields.ptr[f].ty, ac != NULL && f < ac->fields.len ? ac->fields.ptr[f]->ty : NULL, depth)) return true;
        }
      } else {
        for (size_t i = 0; i < def->fields.len; i++)
          if (field_needs_drop(prog, ty, def, def->fields.ptr[i].ty, decl != NULL && decl->kind == MS_D_TYPE && i < decl->u.type.fields.len ? decl->u.type.fields.ptr[i]->ty : NULL, depth)) return true;
      }
      return false;
    }
  }
  if (k == MS_TY_VARIABLE) {
    const MsTyVariable *tv = ms_ty_variable((MsTyTable *)(uintptr_t)t, ty);
    for (size_t i = 0; tv != NULL && i < tv->bounds.len; i++) {
      const MsTy b = tv->bounds.ptr[i];
      if (!ms_ty_is(t, b, MS_BUILTIN_TypeSet) || ms_ty_arg_count(t, b) == 0) continue;
      bool all_copy = true;
      const MsTy *members = ms_ty_args(t, b);
      for (size_t j = 0; j < ms_ty_arg_count(t, b) && all_copy; j++) {
        if (ty_needs_drop_depth(prog, members[j], depth + 1)) all_copy = false;
      }
      if (all_copy) return false;
    }
  }
  return true;
}

bool hir_ty_needs_drop(const MsCheckProgram *prog, MsTy ty) { return ty_needs_drop_depth(prog, ty, 0); }

bool hir_ty_has_own_cleanup(const MsCheckProgram *prog, MsTy ty) {
  if (prog == NULL || ty == MS_TY_NONE) return false;
  const MsTyKind k = ms_ty_kind(&prog->types, ty);
  if (k == MS_TY_TYPE || k == MS_TY_ALTERNATIVE) {
    const MsDef *def = ms_check_def_of(prog, ty);
    if (def != NULL && def_has_cleanup_method(prog, def, ty)) return true;
  }
  return ms_check_closeable((MsCheckProgram *)(uintptr_t)prog, ty);
}

uint32_t hir_term_succ_count(const HirTerm *t) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target != HIR_NO_BLOCK ? 1u : 0u;
  case HT_BRANCH: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK && t->alt != t->target ? 1u : 0u);
  case HT_SWITCH: return t->narms + (t->target != HIR_NO_BLOCK ? 1u : 0u);
  case HT_CALL: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_UNSET:
  case HT_RETURN:
  case HT_UNREACHABLE: return 0u;
  }
  return 0u;
}

HirBlock hir_term_succ_at(const HirTerm *t, uint32_t i) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target;
  case HT_BRANCH: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_SWITCH: return i < t->narms ? t->arms[i].target : t->target;
  case HT_CALL: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_UNSET:
  case HT_RETURN:
  case HT_UNREACHABLE: return HIR_NO_BLOCK;
  }
  return HIR_NO_BLOCK;
}

HirLocal hir_ensure_drop_flag(HirFunc *fn, HirLocal *flags, HirPlaceId pid, HirOwnStats *stats) {
  if (flags[pid] == HIR_NO_LOCAL) {
    const HirLocal root = fn->places.ptr[pid].root;
    const HirLocal fid = (HirLocal)fn->locals.len;
    hir_local_list_push(&fn->locals, (HirLocalInfo){
        .name = 0, .ty = MS_TY_NONE, .pos = fn->locals.ptr[root].pos, .ast = fn->locals.ptr[root].ast,
        .check_local = UINT32_MAX, .flags = HIR_LF_FLAG});
    flags[pid] = fid;
    if (stats != NULL) stats->flags_allocated++;
  }
  return flags[pid];
}

void hir_park_place(HirFunc *fn, HirPlaceId pid, HirParkedCloseList *parked, HirStmtList *out, MsPos pos, MsNode ast) {
  const HirPlace p = fn->places.ptr[pid];
  const HirLocal old_loc = (HirLocal)fn->locals.len;
  hir_local_list_push(&fn->locals, (HirLocalInfo){.ty = p.ty, .pos = pos, .ast = ast, .check_local = UINT32_MAX, .flags = HIR_LF_TEMP});
  const HirPlaceId old_pid = hir_place_intern(fn, old_loc, NULL, 0, p.ty);
  const HirLocal fid = (HirLocal)fn->locals.len;
  hir_local_list_push(&fn->locals, (HirLocalInfo){.ty = MS_TY_NONE, .pos = pos, .ast = ast, .check_local = UINT32_MAX, .flags = HIR_LF_TEMP | HIR_LF_FLAG});
  hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = old_pid, .local = fid});
  hir_stmt_list_push(out, (HirStmt){.kind = HS_ASSIGN, .ast = ast, .pos = pos, .dst = old_pid,
                                    .rvalue = (HirRvalue){.kind = HRV_USE, .ty = p.ty, .a = (HirOperand){.place = pid, .mode = HIR_MOVE, .ast = ast}}});
  hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = fid, .flag_val = true});
  hir_parked_close_list_push(parked, (HirParkedClose){.owner = p.root, .place = old_pid, .flag = fid});
}

static void emit_drop_place(HirFunc *fn, HirPlaceId pid, const uint8_t *st, HirLocal *flags, uint32_t nplaces,
                            HirStmtList *out, MsPos pos, MsNode ast, HirOwnStats *stats) {
  const HirLocal fid =
      (pid < nplaces && st[pid] == HSTATE_MAYBE && flags != NULL) ? hir_ensure_drop_flag(fn, flags, pid, stats) : HIR_NO_LOCAL;
  hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = pid, .local = fid});
  if (fid != HIR_NO_LOCAL) hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = fid, .flag_val = false});
  if (stats != NULL) stats->drops_inserted++;
}

static bool has_partial_desc(const HirFunc *fn, HirPlaceId pid, const uint8_t *st, uint32_t nplaces) {
  for (uint32_t k = 0; k < nplaces; k++) {
    if (hir_place_is_strict_ancestor(fn, pid, k) && (st[k] == HSTATE_MOVED || st[k] == HSTATE_MAYBE)) return true;
  }
  return false;
}

static HirPlaceId find_child_place(const HirFunc *fn, HirPlaceId pid, uint32_t nplaces, uint32_t cidx, uint32_t fidx) {
  const HirPlace parent = fn->places.ptr[pid];
  const uint32_t want_len = parent.proj_len + (cidx != UINT32_MAX ? 2u : 1u);
  for (uint32_t j = 0; j < nplaces; j++) {
    const HirPlace c = fn->places.ptr[j];
    if (c.root != parent.root || c.proj_len != want_len || !hir_place_is_strict_ancestor(fn, pid, j)) continue;
    const HirProj *p = &fn->projs.ptr[c.proj_at + parent.proj_len];
    if (cidx != UINT32_MAX) {
      if (p[0].kind == HP_CASE && p[0].idx == cidx && p[1].kind == HP_FIELD && p[1].idx == fidx) return j;
    } else if (p[0].kind == HP_FIELD && p[0].idx == fidx) {
      return j;
    }
  }
  return HIR_NO_PLACE;
}

static HirPlaceId synth_child_place(HirFunc *fn, HirPlaceId pid, uint32_t cidx, uint32_t fidx, MsTy ty) {
  const HirPlace parent = fn->places.ptr[pid];
  const uint32_t at = (uint32_t)fn->projs.len;
  for (uint32_t k = 0; k < parent.proj_len; k++) hir_proj_list_push(&fn->projs, fn->projs.ptr[parent.proj_at + k]);
  if (cidx != UINT32_MAX) hir_proj_list_push(&fn->projs, (HirProj){.kind = HP_CASE, .idx = cidx});
  hir_proj_list_push(&fn->projs, (HirProj){.kind = HP_FIELD, .idx = fidx});
  const HirPlaceId synth = (HirPlaceId)fn->places.len;
  hir_place_list_push(&fn->places, (HirPlace){.root = parent.root, .proj_at = at, .proj_len = parent.proj_len + (cidx != UINT32_MAX ? 2u : 1u), .ty = ty});
  return synth;
}

static void emit_partial_field(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId pid, uint32_t cidx, uint32_t idx,
                               MsTy fty, const uint8_t *st, HirLocal *flags, uint32_t nplaces, HirParkedCloseList *parked,
                               HirStmtList *out, MsPos pos, MsNode ast, HirOwnStats *stats) {
  if (!hir_ty_needs_drop(prog, fty)) return;
  const HirPlaceId child = find_child_place(fn, pid, nplaces, cidx, idx);
  const bool can_park = cidx == UINT32_MAX && parked != NULL && ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, fty);
  if (child != HIR_NO_PLACE) {
    if (st[child] == HSTATE_MOVED || st[child] == HSTATE_UNINIT) return;
    if (has_partial_desc(fn, child, st, nplaces)) {
      hir_emit_partial_drops(prog, fn, child, st, flags, nplaces, parked, out, pos, ast, stats);
      return;
    }
    if (st[child] != HSTATE_MAYBE && can_park) {
      hir_park_place(fn, child, parked, out, pos, ast);
      if (stats != NULL) stats->drops_inserted++;
    } else {
      emit_drop_place(fn, child, st, flags, nplaces, out, pos, ast, stats);
    }
    return;
  }
  const HirPlaceId synth = synth_child_place(fn, pid, cidx, idx, fty);
  const HirLocal guard = (pid < nplaces && st[pid] == HSTATE_MAYBE && flags != NULL && flags[pid] != HIR_NO_LOCAL) ? flags[pid] : HIR_NO_LOCAL;
  if (guard == HIR_NO_LOCAL && can_park) hir_park_place(fn, synth, parked, out, pos, ast);
  else hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = synth, .local = guard});
  if (stats != NULL) stats->drops_inserted++;
}

static void emit_opt_release_box(HirPlaceId pid, const uint8_t *st, HirLocal *flags, uint32_t nplaces,
                                 HirStmtList *out, MsPos pos, MsNode ast) {
  const HirLocal g = (pid < nplaces && st[pid] == HSTATE_MAYBE && flags != NULL && flags[pid] != HIR_NO_LOCAL) ? flags[pid] : HIR_NO_LOCAL;
  hir_stmt_list_push(out, (HirStmt){.kind = HS_RELEASE_BOX, .ast = ast, .pos = pos, .dst = pid, .local = g, .rvalue.ref_id = 1u});
  if (g != HIR_NO_LOCAL) hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = g, .flag_val = false});
}

void hir_emit_partial_drops(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId pid, const uint8_t *st,
                            HirLocal *flags, uint32_t nplaces, HirParkedCloseList *parked, HirStmtList *out,
                            MsPos pos, MsNode ast, HirOwnStats *stats) {
  MsTy ty = fn->places.ptr[pid].ty;
  const MsTy inner = ms_ty_unwrap_nullable(&prog->types, ty);
  bool narrowed_inner = false;
  if (inner != MS_TY_NONE) {
    const HirPlace parent = fn->places.ptr[pid];
    const HirPlaceId pay = find_child_place(fn, pid, nplaces, 1u, 0u);
    if (pay != HIR_NO_PLACE) {
      if (st[pay] == HSTATE_MOVED || st[pay] == HSTATE_UNINIT) return;
      if (has_partial_desc(fn, pay, st, nplaces)) { hir_emit_partial_drops(prog, fn, pay, st, flags, nplaces, parked, out, pos, ast, stats); emit_opt_release_box(pid, st, flags, nplaces, out, pos, ast); return; }
      if (st[pay] == HSTATE_MAYBE && flags != NULL) {
        const HirLocal fid = hir_ensure_drop_flag(fn, flags, pay, stats);
        hir_stmt_list_push(out, (HirStmt){.kind = HS_DROP, .ast = ast, .pos = pos, .dst = pid, .local = fid});
        hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = fid, .flag_val = false});
        if (stats != NULL) stats->drops_inserted++;
        return;
      }
    } else {
      for (uint32_t k = 0; k < nplaces; k++) {
        if (!hir_place_is_strict_ancestor(fn, pid, k) || (st[k] != HSTATE_MOVED && st[k] != HSTATE_MAYBE)) continue;
        if (fn->projs.ptr[fn->places.ptr[k].proj_at + parent.proj_len].kind == HP_CASE) {
          hir_emit_partial_drops(prog, fn, synth_child_place(fn, pid, 1u, 0u, inner), st, flags, nplaces, parked, out, pos, ast, stats);
          emit_opt_release_box(pid, st, flags, nplaces, out, pos, ast);
          return;
        }
        narrowed_inner = true; break;
      }
    }
    if (!narrowed_inner) { emit_drop_place(fn, pid, st, flags, nplaces, out, pos, ast, stats); return; }
    ty = inner;
  }
  const MsDef *def = ms_check_def_of(prog, ty);
  const MsTy *targs = ms_ty_args(&prog->types, ty);
  const size_t ntargs = ms_ty_arg_count(&prog->types, ty);
  if (def != NULL && ms_ty_kind(&prog->types, ty) == MS_TY_ALTERNATIVE && def->cases.len > 0) {
    const HirPlace parent = fn->places.ptr[pid];
    uint32_t cidx = UINT32_MAX;
    for (uint32_t j = 0; j < nplaces; j++) {
      const HirPlace c = fn->places.ptr[j];
      if (c.root == parent.root && c.proj_len > parent.proj_len && hir_place_is_strict_ancestor(fn, pid, j) &&
          st[j] == HSTATE_MOVED && fn->projs.ptr[c.proj_at + parent.proj_len].kind == HP_CASE) {
        cidx = fn->projs.ptr[c.proj_at + parent.proj_len].idx;
        break;
      }
    }
    if (cidx >= def->cases.len) { emit_drop_place(fn, pid, st, flags, nplaces, out, pos, ast, stats); return; }
    const MsTyCase *mc = &def->cases.ptr[cidx];
    for (uint32_t fi = (uint32_t)mc->fields.len; fi > 0; fi--) {
      MsTy fty = mc->fields.ptr[fi - 1].ty;
      if (ntargs > 0 && def->variables.len == ntargs) fty = ms_ty_subst((MsTyTable *)(uintptr_t)&prog->types, fty, def->variables.ptr, targs, ntargs);
      emit_partial_field(prog, fn, pid, cidx, fi - 1, fty, st, flags, nplaces, parked, out, pos, ast, stats);
    }
    const HirPlaceId c0 = mc->fields.len == 1 ? find_child_place(fn, pid, nplaces, cidx, 0) : HIR_NO_PLACE;
    if ((c0 == HIR_NO_PLACE || st[c0] != HSTATE_MOVED) && mc->fields.len > 0) {
      const HirLocal guard = (pid < nplaces && st[pid] == HSTATE_MAYBE && flags != NULL && flags[pid] != HIR_NO_LOCAL) ? flags[pid] : HIR_NO_LOCAL;
      hir_stmt_list_push(out, (HirStmt){.kind = HS_RELEASE_BOX, .ast = ast, .pos = pos, .dst = pid, .local = guard, .rvalue.ref_id = cidx});
      if (guard != HIR_NO_LOCAL) hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = guard, .flag_val = false});
    }
    return;
  }
  if (def == NULL || ms_ty_kind(&prog->types, ty) != MS_TY_TYPE || def->fields.len == 0) return;
  for (uint32_t fi = (uint32_t)def->fields.len; fi > 0; fi--) {
    MsTy fty = def->fields.ptr[fi - 1].ty;
    if (ntargs > 0 && def->variables.len == ntargs) fty = ms_ty_subst((MsTyTable *)(uintptr_t)&prog->types, fty, def->variables.ptr, targs, ntargs);
    emit_partial_field(prog, fn, pid, UINT32_MAX, fi - 1, fty, st, flags, nplaces, parked, out, pos, ast, stats);
  }
  if (narrowed_inner) emit_opt_release_box(pid, st, flags, nplaces, out, pos, ast);
  else if (pid < nplaces && st[pid] == HSTATE_MAYBE && flags != NULL && flags[pid] != HIR_NO_LOCAL)
    hir_stmt_list_push(out, (HirStmt){.kind = HS_SET_FLAG, .ast = ast, .pos = pos, .local = flags[pid], .flag_val = false});
}

HirPlaceId *hir_build_switch_arm_scrutinees(MsArena *arena, const MsCheckProgram *prog, const HirFunc *fn,
                                            uint32_t nplaces) {
  const uint32_t nb = (uint32_t)fn->blocks.len;
  HirPlaceId *out = MS_ARENA_NEW_ARRAY_UNINIT(arena, HirPlaceId, nb + 1);
  uint8_t *npreds = MS_ARENA_NEW_ARRAY(arena, uint8_t, nb + 1);
  for (uint32_t b = 0; b < nb; b++) out[b] = HIR_NO_PLACE;
  for (uint32_t b = 0; b < nb; b++) {
    const HirTerm *pt = &fn->blocks.ptr[b].term;
    const uint32_t ns = hir_term_succ_count(pt);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hir_term_succ_at(pt, s);
      if (sb >= nb) continue;
      bool dup = false;
      for (uint32_t k = 0; k < s; k++) {
        if (hir_term_succ_at(pt, k) == sb) { dup = true; break; }
      }
      if (dup) continue;
      if (npreds[sb] < 2) npreds[sb]++;
      if (npreds[sb] == 1 && pt->kind == HT_SWITCH) out[sb] = pt->value.place;
      else out[sb] = HIR_NO_PLACE;
    }
  }
  for (uint32_t b = 0; b < nb; b++) {
    const HirPlaceId found = out[b];
    if (found == HIR_NO_PLACE || npreds[b] != 1 || found >= nplaces || fn->places.ptr[found].proj_len != 0) {
      out[b] = HIR_NO_PLACE;
      continue;
    }
    const uint16_t fl = fn->locals.ptr[fn->places.ptr[found].root].flags;
    if ((fl & (HIR_LF_TEMP | HIR_LF_ALIAS)) != 0 || ((fl & HIR_LF_PARAM) != 0 && (fl & HIR_LF_MOVE) == 0) ||
        !hir_ty_needs_drop(prog, fn->places.ptr[found].ty)) {
      out[b] = HIR_NO_PLACE;
    }
  }
  return out;
}

static bool hir_expr_is_held_place(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *e) {
  while (e != NULL) {
    if (e->kind == MS_E_MEMBER) { e = e->u.member.left; continue; }
    if (e->kind == MS_E_INDEX) { e = e->u.bin.left; continue; }
    if (e->kind == MS_E_NAME) return ms_facts_use(facts, e->id) != MS_USE_MOVE;
    if (e->kind == MS_E_CALL) return hir_bind_is_place_call(prog, facts, e, ms_facts_type(facts, e->id));
    return false;
  }
  return false;
}

static bool hir_type_ref_is_ref(const MsTypeRef *r) {
  return r != NULL && (r->is_ref || (r->args.len == 1 && r->args.ptr[0]->is_ref));
}

bool hir_if_var_is_place_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL || expr->kind != MS_E_CALL) return false;
  const MsCall *c = ms_facts_call(facts, expr->id);
  if (c == NULL || c->callee_ty == MS_TY_NONE) return false;
  bool is_ref = ms_ty_result_ref(&prog->types, c->callee_ty);
  if (!is_ref) {
    const MsFunc *cf = hir_find_func((MsCheckProgram *)(uintptr_t)prog, &c->callee);
    is_ref = cf != NULL && hir_type_ref_is_ref(cf->result);
  }
  return is_ref && ms_ty_is(&prog->types, ms_ty_result(&prog->types, c->callee_ty), MS_BUILTIN_Nullable);
}

void hir_for_iter_classify(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *iter_expr, MsTy ety,
                           bool *is_range_out, bool *is_seq_out) {
  MsTy iter_ty = ms_facts_type(facts, iter_expr->id);
  for (size_t ci = 0; ci < facts->conversions.len; ci++) {
    const MsConversion *c = &facts->conversions.ptr[ci];
    if (c->node == iter_expr->id && c->kind == MS_CONV_NARROW) iter_ty = c->to;
  }
  const MsExpr *rcallee = iter_expr->kind == MS_E_CALL ? iter_expr->u.call.callee : NULL;
  if (rcallee != NULL && rcallee->kind == MS_E_APPLY) rcallee = rcallee->u.apply.left;
  const bool is_range =
      iter_expr->kind == MS_E_CALL && iter_expr->u.call.args.len == 2 && rcallee != NULL &&
      rcallee->kind == MS_E_NAME &&
      (ms_span_is_text(ms_names_span(prog->names, rcallee->u.sym), "..") ||
       ms_span_is_text(ms_names_span(prog->names, rcallee->u.sym), "range")) &&
      (ms_ty_is(&prog->types, ety, MS_BUILTIN_Int) || ms_ty_is(&prog->types, ety, MS_BUILTIN_UInt) ||
       ms_ty_is(&prog->types, ety, MS_BUILTIN_UInt64));
  const bool owned_res_seq = ms_facts_use(facts, iter_expr->id) == MS_USE_MOVE &&
                             ms_check_holds_resource((MsCheckProgram *)(uintptr_t)prog, ety);
  const MsTy base_iter = ms_ty_unref(&prog->types, iter_ty);
  *is_range_out = is_range;
  *is_seq_out = !is_range && !owned_res_seq &&
                (ms_ty_is(&prog->types, base_iter, MS_BUILTIN_List) ||
                 ms_ty_is(&prog->types, base_iter, MS_BUILTIN_Bytes) ||
                 ms_ty_is(&prog->types, base_iter, MS_BUILTIN_Array));
}

HirPlaceId hir_unwrap_place(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId inner, MsTy inner_ty, MsTy payload_ty) {
  const bool is_opt = ms_ty_is(&prog->types, inner_ty, MS_BUILTIN_Nullable);
  const HirPlaceId c = hir_place_extend(fn, inner, (HirProj){.kind = HP_CASE, .idx = is_opt ? 1u : 0u}, MS_TY_NONE);
  return hir_place_extend(fn, c, (HirProj){.kind = HP_FIELD, .idx = 0}, payload_ty);
}

bool hir_is_generic_apply(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr) {
  if (expr->kind != MS_E_APPLY || expr->u.apply.types.len == 0) return false;
  const MsRef *named = ms_facts_ref(facts, expr->id);
  if (named == NULL) return false;
  if (named->kind == MS_REF_FUNCTION) return true;
  const MsTy left_ty = ms_facts_type(facts, expr->u.apply.left->id);
  return expr->u.apply.left->kind == MS_E_MEMBER && left_ty != MS_TY_NONE &&
         ms_ty_kind(&prog->types, left_ty) == MS_TY_FUNCTION &&
         (named->kind == MS_REF_METHOD || (named->kind == MS_REF_NATIVE && named->owner != MS_TY_NONE) ||
          named->kind == MS_REF_OPERATION);
}

bool hir_arm_is_opt_some(const MsCheckProgram *prog, const MsArm *arm) {
  if (arm->bare) return true;
  if (arm->path == NULL) return false;
  if (arm->path->kind == MS_E_NAME) return ms_span_is_text(ms_names_span(prog->names, arm->path->u.sym), "some");
  if (arm->path->kind == MS_E_MEMBER) return ms_span_is_text(ms_names_span(prog->names, arm->path->u.member.name), "some");
  return false;
}

bool hir_is_c_read_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr) {
  if (expr == NULL || expr->kind != MS_E_CALL || expr->u.call.args.len != 0) return false;
  const MsCall *call = ms_facts_call(facts, expr->id);
  if (call == NULL || call->callee.kind != MS_REF_NATIVE) return false;
  const MsExpr *cal = expr->u.call.callee;
  if (cal == NULL || cal->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(prog->names, cal->u.member.name), "read")) {
    return false;
  }
  MsTy rty = ms_ty_unref(&prog->types, ms_facts_type(facts, cal->u.member.left->id));
  if (ms_ty_is(&prog->types, rty, MS_BUILTIN_Nullable) && ms_ty_arg_count(&prog->types, rty) == 1) {
    rty = ms_ty_args(&prog->types, rty)[0];
  }
  if (!ms_ty_is(&prog->types, rty, MS_BUILTIN_Ptr) && !ms_ty_is(&prog->types, rty, MS_BUILTIN_ConstPtr)) return false;
  const MsTy res = ms_facts_type(facts, expr->id);
  return res != MS_TY_NONE && ms_ty_kind(&prog->types, res) == MS_TY_TYPE &&
         ms_ty_builtin(&prog->types, res) == MS_BUILTIN_NONE;
}

bool hir_bind_is_place_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr, MsTy pty) {
  if (expr == NULL || expr->kind != MS_E_CALL || pty == MS_TY_NONE) return false;
  if (ms_facts_use(facts, expr->id) == MS_USE_MOVE) return false;
  const MsCall *c = ms_facts_call(facts, expr->id);
  if (c == NULL || c->callee_ty == MS_TY_NONE) return false;
  if (c->callee.kind != MS_REF_FUNCTION && c->callee.kind != MS_REF_METHOD &&
      c->callee.kind != MS_REF_OPERATION && c->callee.kind != MS_REF_NATIVE) return false;
  bool is_ref = ms_ty_result_ref(&prog->types, c->callee_ty);
  if (!is_ref && c->callee.kind == MS_REF_OPERATION) {
    const MsFunc *cf = hir_find_func((MsCheckProgram *)(uintptr_t)prog, &c->callee);
    is_ref = cf != NULL && cf->result != NULL && cf->result->is_ref;
  }
  if (!is_ref) return false;
  const MsTy res = ms_ty_result(&prog->types, c->callee_ty);
  if (ms_ty_is(&prog->types, res, MS_BUILTIN_Nullable)) return false;
  const MsTyKind pk = ms_ty_kind(&prog->types, pty);
  if (pk == MS_TY_CONTRACT || pk == MS_TY_PRIMITIVE) return false;
  const bool has_recv = expr->u.call.callee != NULL && expr->u.call.callee->kind == MS_E_MEMBER &&
                        (c->callee.kind == MS_REF_METHOD || c->callee.kind == MS_REF_OPERATION);
  if (has_recv && (c->arg_count == 0 || (c->args[0].flags & MS_PARAM_HOLD) != 0) &&
      !hir_expr_is_held_place(prog, facts, expr->u.call.callee->u.member.left)) {
    return false;
  }
  for (uint32_t i = has_recv ? 1u : 0u; i < c->arg_count; i++) {
    if ((c->args[i].flags & MS_PARAM_HOLD) == 0) continue;
    const MsExpr *ae = NULL;
    for (uint32_t k = 0; k < expr->u.call.args.len; k++) {
      if (expr->u.call.args.ptr[k].value->id == c->args[i].node.node) { ae = expr->u.call.args.ptr[k].value; break; }
    }
    if (!hir_expr_is_held_place(prog, facts, ae)) return false;
  }
  return true;
}

HirProgram *ms_hir_build_program(const MsCheckProgram *program) {
  HirProgram *hir = ms_alloc_zeroed(sizeof *hir);
  hir->arena = ms_arena_new();
  for (uint32_t m = 0; m < program->modules.len; m++) {
    const MsModuleInfo *mod = &program->modules.ptr[m];
    MsTy fixture_ty = MS_TY_NONE;
    MsName mf_name = MS_NAME_EMPTY;
    if (ms_names_find(program->names, ms_span_of_text("make_fixture"), &mf_name)) {
      const MsSymbolId *mf = ms_scope_get(&mod->scope, mf_name);
      if (mf != NULL && program->symbols.ptr[*mf].kind == MS_SYMBOL_FN && program->symbols.ptr[*mf].ty != MS_TY_NONE) {
        fixture_ty = ms_ty_result(&program->types, program->symbols.ptr[*mf].ty);
      }
    }
    for (uint32_t d = 0; mod->tree != NULL && !mod->missing && d < mod->tree->ndecls; d++) {
      const MsDecl *decl = mod->tree->decls[d];
      if (decl->kind == MS_D_FN && !decl->u.fn.external && !decl->u.fn.deferred) {
        const MsSymbolId sid = ms_check_decl_symbol((MsCheckProgram *)(uintptr_t)program, m, decl->id);
        const MsTy fty = sid != 0 && sid < program->symbols.len ? program->symbols.ptr[sid].ty : ms_facts_type(&mod->facts, decl->id);
        const MsTy ret = ms_ty_kind(&program->types, fty) == MS_TY_FUNCTION ? ms_ty_result(&program->types, fty) : MS_TY_NONE;
        (void)hir_build_top_func(hir, program, m, decl->id, decl->u.fn.name, decl->u.fn.params, ret, decl->u.fn.body, 0, MS_TY_NONE, 0, decl->pos);
      } else if (decl->kind == MS_D_IMPL || decl->kind == MS_D_INTERFACE) {
        const uint32_t n = decl->kind == MS_D_IMPL ? decl->u.impl.methods.len : decl->u.iface.methods.len;
        MsMethod *const *methods = decl->kind == MS_D_IMPL ? decl->u.impl.methods.ptr : decl->u.iface.methods.ptr;
        for (uint32_t i = 0; i < n; i++) {
          const MsMethod *meth = methods[i];
          if (meth->func.external || meth->func.bodiless || meth->func.deferred) continue;
          const MsMethodEntry *me = ms_check_method_at(program, m, meth->id);
          const MsTy mty = me != NULL ? me->ty : ms_facts_type(&mod->facts, meth->id);
          const MsTy ret = ms_ty_kind(&program->types, mty) == MS_TY_FUNCTION ? ms_ty_result(&program->types, mty) : MS_TY_NONE;
          const uint8_t mk = meth->consuming ? 3 : (meth->mutating ? 2 : 1);
          (void)hir_build_top_func(hir, program, m, meth->id, meth->func.name, meth->func.params, ret, meth->func.body, mk, MS_TY_NONE, 0, meth->pos);
        }
      } else if (decl->kind == MS_D_TEST) {
        const uint8_t tk = decl->u.test.verify ? 3u : decl->u.test.bench ? 2u : 1u;
        (void)hir_build_top_func(hir, program, m, decl->id, 0, (MsParams){0}, MS_TY_NONE, decl->u.test.body, 0,
                                 decl->u.test.verify ? MS_TY_NONE : fixture_ty, tk, decl->pos);
      }
    }
  }
  return hir;
}

HirPlaceId hir_place_extend(HirFunc *fn, HirPlaceId base_id, HirProj proj, MsTy ty) {
  const HirPlace base = fn->places.ptr[base_id];
  HirProj stack_projs[16];
  const uint32_t len = base.proj_len + 1;
  HirProj *buf = len <= 16 ? stack_projs : ms_alloc(len * sizeof *buf);
  for (uint32_t i = 0; i < base.proj_len; i++) buf[i] = fn->projs.ptr[base.proj_at + i];
  buf[base.proj_len] = proj;
  const HirPlaceId id = hir_place_intern(fn, base.root, buf, len, ty);
  if (buf != stack_projs) ms_free(buf);
  return id;
}

bool hir_call_arg_is_var(const MsCall *call, MsNode node, bool call_returns_ref) {
  const uint8_t mask = (uint8_t)(MS_PARAM_VAR | (call_returns_ref ? MS_PARAM_HOLD : 0));
  for (uint32_t i = 0; call != NULL && i < call->arg_count; i++)
    if (call->args[i].source == MS_ARG_WRITTEN && call->args[i].node.node == node)
      return (call->args[i].flags & mask) != 0;
  return false;
}

void hir_rvalue_clear_unused(HirRvalue *rv) {
  const HirOperand none = {.place = HIR_NO_PLACE, .mode = HIR_COPY, .ast = 0};
  switch ((HirRvalueKind)rv->kind) {
  case HRV_CONST_INT: case HRV_CONST_BOOL: case HRV_CONST_VOID: case HRV_CONST_TEXT:
  case HRV_MAKE_LIST: case HRV_MAKE_TEXT: case HRV_MAKE_CLOSURE:
    rv->a = none;
    rv->b = none;
    break;
  case HRV_MAKE_MAP:
    if (!rv->flag) { rv->a = none; rv->b = none; }
    break;
  case HRV_ITER_INIT:
    if (rv->op != 1) rv->b = none;
    break;
  case HRV_USE: case HRV_UNARY: case HRV_CONVERT: case HRV_ADDR_OF: case HRV_TAG:
  case HRV_LEN: case HRV_ITER_NEXT: case HRV_REF: case HRV_BENCH_SINK:
    rv->b = none;
    break;
  case HRV_BINARY: case HRV_PROBE:
    break;
  }
}

void ms_hir_program_free(HirProgram *hir) {
  if (hir == NULL) return;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    HirFunc *fn = &hir->funcs.ptr[i];
    for (size_t b = 0; b < fn->blocks.len; b++) hir_stmt_list_free(&fn->blocks.ptr[b].stmts);
    hir_block_list_free(&fn->blocks);
    hir_meta_loop_list_free(&fn->meta_loops);
    hir_place_list_free(&fn->places);
    hir_proj_list_free(&fn->projs);
    hir_capture_list_free(&fn->captures);
    hir_local_list_free(&fn->locals);
  }
  hir_func_list_free(&hir->funcs);
  ms_arena_free(&hir->arena);
  ms_free(hir);
}

void hir_program_free_cb(void *p) { ms_hir_program_free(p); }

HirProgram *ms_hir_attach(MsCheckProgram *program) {
  if (program == NULL) return NULL;
  if (program->hir != NULL) return program->hir;
  HirProgram *hir = ms_hir_build_program(program);
  (void)ms_hir_own_program(program, hir, NULL, NULL);
  program->hir = hir;
  program->hir_free = hir_program_free_cb;
  return hir;
}

const HirFunc *ms_hir_find_func(const HirProgram *hir, uint32_t module, MsNode node) {
  if (hir == NULL) return NULL;
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (hir->funcs.ptr[i].module == module && hir->funcs.ptr[i].node == node) return &hir->funcs.ptr[i];
  }
  return NULL;
}

uint32_t ms_hir_build_default_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module,
                                   MsParams prev_params, const MsDef *rec_def, MsTy self_ty, const MsExpr *expr) {
  if (hir == NULL || prog == NULL || expr == NULL || module >= prog->modules.len) return HIR_NO_FUNC;
  const uint32_t want_nparams = prev_params.len + (self_ty != MS_TY_NONE ? 1u : 0u);
  for (size_t i = 0; i < hir->funcs.len; i++) {
    if (hir->funcs.ptr[i].module == module && hir->funcs.ptr[i].node == expr->id && !hir->funcs.ptr[i].is_lambda &&
        hir->funcs.ptr[i].nparams == want_nparams) {
      return hir->funcs.ptr[i].id;
    }
  }
  const size_t before = hir->funcs.len;
  MsStmt ret_stmt = {.id = expr->id, .pos = expr->pos, .kind = MS_S_RETURN, .u.expr = (MsExpr *)(uintptr_t)expr};
  MsStmt *stmt_ptr = &ret_stmt;
  const MsTy ret_ty = ms_facts_type(&prog->modules.ptr[module].facts, expr->id);
  const uint32_t id = hir_build_top_func(hir, prog, module, expr->id, MS_NAME_EMPTY, prev_params, ret_ty,
                                         (MsStmts){.ptr = &stmt_ptr, .len = 1}, self_ty != MS_TY_NONE ? 1u : 0u,
                                         MS_TY_NONE, 0, expr->pos);
  if (id < hir->funcs.len && (rec_def != NULL || self_ty != MS_TY_NONE)) {
    HirFunc *fn = &hir->funcs.ptr[id];
    if (self_ty != MS_TY_NONE && fn->nparams > 0 && fn->locals.ptr[0].ty == MS_TY_NONE) {
      fn->locals.ptr[0].ty = self_ty;
    }
    if (rec_def != NULL) {
      for (uint32_t k = 0; k < fn->nparams && k < rec_def->fields.len; k++) {
        if (fn->locals.ptr[k].ty == MS_TY_NONE) fn->locals.ptr[k].ty = rec_def->fields.ptr[k].ty;
      }
    }
    for (size_t pi = 0; pi < fn->places.len; pi++) {
      if (fn->places.ptr[pi].proj_len == 0 && fn->places.ptr[pi].ty == MS_TY_NONE &&
          fn->places.ptr[pi].root < fn->nparams) {
        fn->places.ptr[pi].ty = fn->locals.ptr[fn->places.ptr[pi].root].ty;
      }
    }
    if (rec_def != NULL) {
      const MsFacts *facts = &prog->modules.ptr[module].facts;
      for (size_t bi = 0; bi < fn->blocks.len; bi++) {
        const HirTerm t = fn->blocks.ptr[bi].term;
        if (t.kind != HT_CALL || t.expr == NULL) continue;
        const MsCall *cc = ms_facts_call(facts, t.ast);
        if (cc == NULL) continue;
        for (uint32_t ai = 0; ai < t.nargs; ai++) {
          if (t.args[ai].place >= fn->places.len) continue;
          const HirLocal root = fn->places.ptr[t.args[ai].place].root;
          if (root >= fn->nparams) continue;
          for (uint32_t ci = 0; ci < cc->arg_count; ci++) {
            if (cc->args[ci].source == MS_ARG_WRITTEN && cc->args[ci].node.node == t.args[ai].ast &&
                (cc->args[ci].flags & MS_PARAM_VAR) != 0) {
              fn->locals.ptr[root].flags |= HIR_LF_VAR;
            }
          }
        }
      }
    }
  }
  for (size_t i = before; i < hir->funcs.len; i++) {
    (void)hir_own_func_in(prog, hir, &hir->funcs.ptr[i], NULL, NULL);
  }
  return id;
}

uint32_t ms_hir_build_expr_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module, const MsExpr *expr) {
  return ms_hir_build_default_func(hir, prog, module, (MsParams){0}, NULL, MS_TY_NONE, expr);
}

uint32_t hir_compute_rpo(const HirFunc *fn, HirBlock *rpo) {
  const uint32_t nb = (uint32_t)fn->blocks.len;
  uint8_t s_seen[64] = {0};
  HirBlock s_bb[64];
  uint32_t s_it[64] = {0};
  uint8_t *seen = nb <= 64 ? s_seen : ms_alloc_zeroed(nb);
  HirBlock *stack_bb = nb <= 64 ? s_bb : ms_alloc(nb * sizeof *stack_bb);
  uint32_t *stack_it = nb <= 64 ? s_it : ms_alloc_zeroed(nb * sizeof *stack_it);
  uint32_t sp = 0, out_len = 0;
  seen[0] = 1;
  stack_bb[sp++] = 0;
  while (sp > 0) {
    const HirBlock bb = stack_bb[sp - 1];
    const HirTerm *term = &fn->blocks.ptr[bb].term;
    const uint32_t ns = hir_term_succ_count(term);
    if (stack_it[sp - 1] < ns) {
      const HirBlock next = hir_term_succ_at(term, stack_it[sp - 1]++);
      if (next < nb && !seen[next]) {
        seen[next] = 1;
        stack_bb[sp] = next;
        stack_it[sp] = 0;
        sp++;
      }
    } else {
      rpo[out_len++] = bb;
      sp--;
    }
  }
  for (uint32_t i = 0; i < out_len / 2; i++) {
    const HirBlock tmp = rpo[i];
    rpo[i] = rpo[out_len - 1 - i];
    rpo[out_len - 1 - i] = tmp;
  }
  if (stack_it != s_it) ms_free(stack_it);
  if (stack_bb != s_bb) ms_free(stack_bb);
  if (seen != s_seen) ms_free(seen);
  return out_len;
}

void hir_build_init_params(HirFunc *fn, const MsCheckProgram *prog, uint32_t module, MsNode node, MsParams params,
                           uint8_t method_kind, MsTy fixture_ty, uint8_t test_kind, bool is_lambda, MsPos pos) {
  const MsFacts *facts = &prog->modules.ptr[module].facts;
  const MsTy fty = ms_facts_type(facts, node);
  const size_t fpc = ms_ty_kind(&prog->types, fty) == MS_TY_FUNCTION ? ms_ty_param_count(&prog->types, fty) : 0;
  const MsTyParam *tp = (fpc == params.len || (method_kind != 0 && fpc == params.len + 1)) ? ms_ty_params(&prog->types, fty) : NULL;
  const uint32_t toff = tp != NULL && fpc == params.len + 1 ? 1u : 0u;
  if (method_kind != 0) {
    const MsMethodEntry *me = ms_check_method_at(prog, module, node);
    const MsTy self_ty = me != NULL ? me->receiver : (toff == 1 ? tp[0].ty : MS_TY_NONE);
    const bool self_move = method_kind == 3 || (toff == 1 && (tp[0].flags & MS_PARAM_MOVE) != 0);
    const uint16_t sflags = (uint16_t)(HIR_LF_PARAM | HIR_LF_SELF | (method_kind == 2 ? HIR_LF_VAR : 0) | (self_move ? HIR_LF_MOVE : 0));
    hir_local_list_push(&fn->locals, (HirLocalInfo){.name = 0, .ty = self_ty, .pos = pos, .ast = node, .check_local = 0, .flags = sflags});
  } else if (test_kind != 0 && fixture_ty != MS_TY_NONE) {
    MsName fix_nm = MS_NAME_EMPTY;
    (void)ms_names_find(prog->names, ms_span_of_text("fixture"), &fix_nm);
    hir_local_list_push(&fn->locals, (HirLocalInfo){
        .name = fix_nm, .ty = fixture_ty, .pos = pos, .ast = node, .check_local = 0, .flags = HIR_LF_PARAM | HIR_LF_VAR});
  }
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    const MsTy pty = ms_facts_type(facts, p->id);
    uint16_t flags = HIR_LF_PARAM;
    if (p->is_mutable) flags |= HIR_LF_VAR;
    if (p->moving || (tp != NULL && (tp[i + toff].flags & MS_PARAM_MOVE) != 0)) flags |= HIR_LF_MOVE;
    if (p->holding) flags |= HIR_LF_HOLD;
    if (is_lambda && p->def != NULL) flags |= HIR_LF_DEFAULTED;
    hir_local_list_push(&fn->locals, (HirLocalInfo){
        .name = p->name, .ty = pty, .pos = p->pos, .ast = p->id, .check_local = (uint32_t)fn->locals.len, .flags = flags});
  }
  fn->nparams = (uint32_t)fn->locals.len;
}

