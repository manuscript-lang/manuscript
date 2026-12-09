/* Owns type syntax: named, function and result types, type cloning, type parameters, and parameters. */
#include "compiler/syntax/parse_internal.h"

MsTypeRefs parse_copy_types(Parser *p, MsTypeRefs types) {
  MsTypeRefs out = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, types.len ? types.len : 1), types.len};
  for (uint32_t i = 0; i < types.len; i++) {
    out.ptr[i] = parse_copy_type(p, types.ptr[i]);
  }
  return out;
}

MsTypeRef *parse_copy_type(Parser *p, const MsTypeRef *t) {
  MsTypeRef *c = MS_ARENA_NEW(p->arena, MsTypeRef);
  *c = (MsTypeRef){.id = parse_new_id(p), .pos = t->pos, .kind = t->kind, .is_ref = t->is_ref};
  if (t->kind == MS_TYPE_NAMED) {
    c->name = t->name;
    c->args = parse_copy_types(p, t->args);
  } else if (t->kind == MS_TYPE_ARRAY) {
    c->array_len = t->array_len;
    c->result = parse_copy_type(p, t->result);
  } else {
    c->params.len = t->params.len;
    c->params.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsParam *, t->params.len ? t->params.len : 1);
    for (uint32_t i = 0; i < t->params.len; i++) {
      const MsParam *q = t->params.ptr[i];
      MsParam *m = MS_ARENA_NEW(p->arena, MsParam);
      *m = (MsParam){.id = parse_new_id(p),
                     .pos = q->pos,
                     .name = q->name,
                     .ty = q->ty != NULL ? parse_copy_type(p, q->ty) : NULL,
                     .def = q->def,
                     .is_mutable = q->is_mutable,
                     .moving = q->moving,
                     .holding = q->holding};
      c->params.ptr[i] = m;
    }
    c->result = parse_copy_type(p, t->result);
  }
  return c;
}

/* `Array[T, N]`: a fixed-size inline C array of N elements of type T. */
MS_NODISCARD static bool array_type(Parser *p, MsToken name, MsTypeRef **out) {
  MsTypeRef *elem = NULL;
  MsToken len_tok = {0};
  if (!parse_need(p, MS_T_LBracket) || !parse_typ(p, &elem)) {
    return false;
  }
  if (parse_take(p, MS_T_RBracket)) { /* Array[T] is no array type: the checker points to List[T] */
    MsTypeRefs args = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, 1), 1};
    args.ptr[0] = elem;
    *out = parse_mk_named_type(p, name.pos, parse_sym(p, name), args);
    return true;
  }
  if (!parse_need(p, MS_T_Comma) || !parse_need_token(p, MS_T_Number, &len_tok)) {
    return false;
  }
  uint64_t len = 0;
  const MsSpan text = parse_text(p, len_tok);
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '_') {
      continue;
    }
    if (text.ptr[i] < '0' || text.ptr[i] > '9') {
      return parse_fail(p, len_tok, ms_span_of_text("fixed-size array length must be a decimal integer"));
    }
    len = len * 10u + (uint64_t)(text.ptr[i] - '0');
    if (len > 1000000u) {
      return parse_fail(p, len_tok, ms_span_of_text("fixed-size array length exceeds maximum (1000000)"));
    }
  }
  if (!parse_need(p, MS_T_RBracket)) {
    return false;
  }
  MsTypeRef *t = MS_ARENA_NEW(p->arena, MsTypeRef);
  *t = (MsTypeRef){.id = parse_new_id(p), .pos = name.pos, .kind = MS_TYPE_ARRAY, .array_len = (uint32_t)len, .result = elem};
  *out = t;
  return true;
}

MS_NODISCARD bool parse_named_type(Parser *p, MsTypeRef **out) {
  MsToken name = {0};
  if (!parse_need_token(p, MS_T_Name, &name)) {
    return false;
  }
  MsName full = parse_sym(p, name);
  if (parse_kind(p) == MS_T_Dot) {
    size_t bm = p->bytes->len;
    parse_bytes_append(p, ms_names_span(p->names, full));
    while (parse_take(p, MS_T_Dot)) {
      parse_bytes_byte(p, '.');
      MsToken part = {0};
      if (!parse_need_token(p, MS_T_Name, &part)) {
        return false;
      }
      parse_bytes_append(p, parse_text(p, part));
    }
    full = ms_names_intern(p->names, parse_bytes_since(p, bm));
    p->bytes->len = bm;
  }
  MsTypeRefs args = {NULL, 0};
  MsSpan full_s = ms_names_span(p->names, full);
  if (parse_kind(p) == MS_T_LBracket && p->speculative == 0 && ms_span_is_text(full_s, "Callable")) {
    return parse_fail(p, parse_peek(p),
                      parse_fmt(p,
                                "there is no %S[...] type; a function type is written fn(Int) Int: parameter types "
                                "in parentheses, then the result type",
                                full_s));
  }
  if (parse_kind(p) == MS_T_LBracket && p->speculative == 0 && ms_span_is_text(full_s, "Nullable")) {
    return parse_fail(
        p, parse_peek(p),
        ms_span_of_text("there is no Nullable[T] spelling; write T? instead, e.g. Int? or (fn(Int) Int)?"));
  }
  if (parse_kind(p) == MS_T_LBracket && ms_span_is_text(full_s, "Array")) {
    return array_type(p, name, out);
  }
  if (parse_take(p, MS_T_LBracket)) {
    if ((p->speculative > 0 && !parse_type_bracket(p, p->at - 1)) || !parse_type_args(p, &args)) {
      return false;
    }
  }
  MsToken lt = parse_peek(p);
  if (lt.kind == MS_T_Lt && p->speculative == 0 && lt.pos.offset == parse_previous(p).end.offset && args.len == 0) {
    return parse_fail(
        p, lt,
        parse_fmt(p, "type arguments use square brackets, not angle brackets; write %S[T] instead of %S<T>",
                  full_s, full_s));
  }
  *out = parse_mk_named_type(p, name.pos, full, args);
  return true;
}

MS_NODISCARD bool parse_type_args(Parser *p, MsTypeRefs *out) {
  size_t m = parse_mark(p);
  for (;;) {
    if (!parse_push_typ(p)) {
      return false;
    }
    if (parse_list_stop(p, MS_T_RBracket)) {
      break;
    }
  }
  if (!parse_need(p, MS_T_RBracket)) {
    return false;
  }
  out->ptr = parse_finish(p, m, &out->len, sizeof(void *), _Alignof(void *));
  return true;
}

MS_NODISCARD bool parse_result_type(Parser *p, MsTypeRef **out) {
  MsToken t = parse_peek(p);
  if (t.kind == MS_T_Arrow) {
    return parse_fail_fix(
        p, t,
        ms_span_of_text(
            "result types follow the parameter list without an arrow; remove '->', e.g. fn f() Void { ... }"),
        ms_span_of_text(""));
  }
  if (t.kind == MS_T_Colon || t.kind == MS_T_FatArrow || t.kind == MS_T_Newline || t.kind == MS_T_BlockOpen) {
    return p->speculative > 0
               ? false
               : parse_fail(p, t,
                            ms_span_of_text("every fn declares its result type after the parameter list, e.g. fn f() Void { ... } (Void when it returns nothing)"));
  }
  return parse_typ(p, out);
}

MS_NODISCARD static bool type_suffix(Parser *p, MsTypeRef *t, MsTypeRef **out) {
  for (;;) {
    MsPos pos = t->pos;
    const char *name;
    MsTypeRef *argv[2];
    uint32_t nargs;
    if (parse_take(p, MS_T_Question)) {
      name = "Nullable";
      argv[0] = t;
      nargs = 1;
    } else if (parse_take(p, MS_T_Bang)) {
      MsToken bang = parse_previous(p), nx = parse_peek(p);
      MsTypeRef *error;
      if (nx.kind == MS_T_Name && nx.lo == bang.hi) {
        if (!parse_named_type(p, &error)) {
          return false;
        }
        if (p->speculative == 0 && error->args.len == 0 && ms_span_is_text(ms_names_span(p->names, error->name), "Error")) {
          offset_list_push(p->redundant_error, (MsOffsetRange){(uint32_t)nx.lo, (uint32_t)nx.hi});
        }
      } else {
        error = parse_mk_named_type(p, pos, parse_intern(p, "Error"), (MsTypeRefs){NULL, 0});
      }
      name = "Result";
      argv[0] = t;
      argv[1] = error;
      nargs = 2;
    } else {
      *out = t;
      return true;
    }
    MsTypeRefs args = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, nargs), nargs};
    __builtin_memcpy(args.ptr, argv, nargs * sizeof(MsTypeRef *));
    t = parse_mk_named_type(p, pos, parse_intern(p, name), args);
  }
}

static bool take_word(Parser *p, const char *word, const MsTok *nexts, size_t n) {
  MsToken t = parse_peek(p);
  if (t.kind == MS_T_Name && parse_text_is(p, t, word)) {
    MsTok k = (MsTok)parse_ahead(p, 1).kind;
    for (size_t i = 0; i < n; i++) {
      if (nexts[i] == k) {
        p->at++;
        return true;
      }
    }
  }
  return false;
}

bool parse_take_move(Parser *p, const MsTok *nexts, size_t n) { return take_word(p, "move", nexts, n); }
bool parse_take_hold(Parser *p, const MsTok *nexts, size_t n) { return take_word(p, "hold", nexts, n); }

MS_NODISCARD bool parse_param_modes(Parser *p, bool allow_fn, bool method_msg, bool *moving, bool *is_mutable,
                                    bool *holding) {
  static const MsTok move_toks[] = {MS_T_Var, MS_T_Name, MS_T_Fn};
  static const MsTok hold_toks[] = {MS_T_Name, MS_T_Fn};
  bool m = parse_take_move(p, move_toks, allow_fn ? 3 : 2), v = parse_take(p, MS_T_Var);
  if (m && v) {
    return parse_fail(p, parse_previous(p),
                      ms_span_of_text(method_msg
                                          ? "a method either takes its receiver with `move` or changes it with `var`, not both"
                                          : "a parameter is either `move` (the callee takes it) or `var` (the callee "
                                            "changes it in place), not both"));
  }
  bool h = parse_take_hold(p, hold_toks, allow_fn ? 2 : 1);
  if (h && m) {
    return parse_fail(p, parse_previous(p),
                      ms_span_of_text(method_msg
                                          ? "a method either takes its receiver with `move` or lets the result keep using it "
                                            "with `hold`, not both"
                                          : "a parameter is either `move` (the callee takes it) or `hold` (the result keeps "
                                            "using it), not both"));
  }
  *moving = m;
  *is_mutable = v;
  *holding = h;
  return true;
}

MS_NODISCARD static bool fn_type(Parser *p, MsToken first, MsTypeRef **out) {
  MsParams params = {NULL, 0};
  p->at++;
  if (!parse_need(p, MS_T_LParen)) {
    return false;
  }
  if (!parse_take(p, MS_T_RParen)) {
    size_t m = parse_mark(p);
    for (uint32_t count = 0;; count++) {
      bool moving = false, is_mutable = false, holding = false;
      MsTypeRef *ty = NULL;
      if (!parse_param_modes(p, true, false, &moving, &is_mutable, &holding) || !parse_typ(p, &ty)) {
        return false;
      }
      MsParam *fp = parse_mk_param(p, ty->pos, parse_numbered_name(p, "_", count), ty, NULL, is_mutable, moving);
      fp->holding = holding;
      parse_push_ptr(p, fp);
      if (parse_list_stop(p, MS_T_RParen)) {
        break;
      }
    }
    if (!parse_need(p, MS_T_RParen)) {
      return false;
    }
    params.ptr = parse_finish(p, m, &params.len, sizeof(void *), _Alignof(void *));
  }
  MsTypeRef *result = NULL;
  if (!parse_typ(p, &result)) {
    return false;
  }
  MsTypeRef *t = MS_ARENA_NEW(p->arena, MsTypeRef);
  *t = (MsTypeRef){.id = parse_new_id(p), .pos = first.pos, .kind = MS_TYPE_FN, .params = params, .result = result};
  *out = t;
  return true;
}

MS_NODISCARD static bool typ_inner(Parser *p, MsTypeRef **out) {
  MsToken first = parse_peek(p);
  if (first.kind == MS_T_Fn) {
    return fn_type(p, first, out);
  }
  MsTypeRef *t;
  bool is_ref = parse_take(p, MS_T_Amp);
  if (is_ref && parse_kind(p) == MS_T_Fn) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("a function value is not written `&fn`; write `fn(...) T`, and take a function you return "
                                      "or store as `move`"));
  }
  if (parse_take(p, MS_T_LParen)) {
    if (!parse_typ(p, &t)) {
      return false;
    }
    if (parse_kind(p) == MS_T_Comma && p->speculative == 0) {
      return parse_fail(
          p, parse_peek(p),
          ms_span_of_text("Manuscript has no tuples; declare a type with 'type Pair { ... }' and named fields to "
                          "return several values, or use a List when the items share one type"));
    }
    if (!parse_need(p, MS_T_RParen)) {
      return false;
    }
  } else if (parse_kind(p) == MS_T_LBracket) {
    return parse_fail(p, parse_peek(p),
                      ms_span_of_text("a fixed-size array is written Array[T, N], e.g. Array[Int16, 3], and only in "
                                      "extern type fields; use List[T] for a growable list"));
  } else if (!parse_named_type(p, &t)) {
    return false;
  }
  t->is_ref = t->is_ref || is_ref;
  return type_suffix(p, t, out);
}

MS_NODISCARD bool parse_typ(Parser *p, MsTypeRef **out) {
  if (!parse_enter(p)) {
    return false;
  }
  MsTypeRef *r = NULL;
  if (!typ_inner(p, &r)) {
    return false;
  }
  p->depth--;
  *out = r;
  return true;
}

MsExpr *parse_implicit_none(Parser *p, const MsTypeRef *t) {
  if (t->kind == MS_TYPE_NAMED && t->args.len == 1 && ms_span_is_text(ms_names_span(p->names, t->name), "Nullable")) {
    return parse_mk_name(p, t->pos, parse_intern(p, "null"));
  }
  return NULL;
}

MS_NODISCARD bool parse_type_params(Parser *p, MsTypeParams *out) {
  MsTypeParams result = {NULL, 0};
  if (!parse_take(p, MS_T_LBracket)) {
    *out = result;
    return true;
  }
  size_t m = parse_mark(p);
  for (;;) {
    MsToken name = {0};
    if (!parse_need_token(p, MS_T_Name, &name)) {
      return false;
    }
    MsTypeRefs bounds = {NULL, 0};
    MsTypeRef *def = NULL;
    if (parse_kind(p) == MS_T_Colon && p->speculative == 0) {
      return parse_fail_fix(p, parse_peek(p),
                            parse_fmt(p, "a type parameter's bound follows its name without ':'; write %S Comparable",
                                      parse_text(p, name)),
                            ms_span_of_text(""));
    }
    if (parse_kind(p) == MS_T_Name) {
      size_t bm = parse_mark(p);
      if (!parse_push_named_type(p)) {
        return false;
      }
      while (parse_take(p, MS_T_Amp)) {
        if (!parse_push_named_type(p)) {
          return false;
        }
      }
      bounds.ptr = parse_finish(p, bm, &bounds.len, sizeof(void *), _Alignof(void *));
      if (parse_kind(p) == MS_T_Plus || parse_kind(p) == MS_T_And) {
        return parse_fail_fix(p, parse_peek(p),
                              ms_span_of_text("combine bounds with '&', as in T Comparable & Clonable"),
                              ms_span_of_text("&"));
      }
    }
    if (parse_take(p, MS_T_Assign) && !parse_typ(p, &def)) {
      return false;
    }
    MsTypeParam *tp = MS_ARENA_NEW(p->arena, MsTypeParam);
    *tp = (MsTypeParam){.id = parse_new_id(p), .pos = name.pos, .name = parse_sym(p, name), .bounds = bounds, .def = def};
    parse_push_ptr(p, tp);
    if (parse_list_stop(p, MS_T_RBracket)) {
      break;
    }
  }
  if (!parse_need(p, MS_T_RBracket)) {
    return false;
  }
  result.ptr = parse_finish(p, m, &result.len, sizeof(void *), _Alignof(void *));
  *out = result;
  return true;
}

MS_NODISCARD bool parse_member_name(Parser *p, MsToken *out) {
  MsToken t = parse_peek(p);
  if (ms_tok_is_contextual((MsTok)t.kind) && parse_starts_type((MsTok)parse_ahead(p, 1).kind) &&
      parse_ahead(p, 1).pos.line == t.pos.line) {
    p->at++;
    *out = t;
    return true;
  }
  return parse_need_token(p, MS_T_Name, out);
}

MS_NODISCARD bool parse_name_type(Parser *p, MsToken name, MsTypeRef **out) {
  MsToken t = parse_peek(p);
  if (p->speculative == 0) {
    MsSpan n = parse_text(p, name);
    if (t.kind == MS_T_Colon) {
      return parse_fail_fix(p, t, parse_fmt(p, "remove the ':' between '%S' and its type; write %S Type", n, n),
                            ms_span_of_text(""));
    }
    if (t.kind == MS_T_Var) {
      return parse_fail(p, t, parse_fmt(p, "'var' goes before the parameter name, not its type; write var %S Type", n));
    }
    if ((t.kind == MS_T_Comma || t.kind == MS_T_RParen) && n.len != 0 && n.ptr[0] >= 'A' && n.ptr[0] <= 'Z') {
      return parse_fail(p, name, parse_fmt(p, "'%S' looks like a type with no name; every parameter is written name Type, e.g. value %S", n, n));
    }
    if (t.kind == MS_T_Comma || t.kind == MS_T_RParen) {
      return parse_fail(p, name,
                        parse_fmt(p, "parameter '%S' has no type; every parameter is written name Type, e.g. %S Int", n, n));
    }
    if (!parse_starts_type((MsTok)t.kind) && !(t.kind == MS_T_LBracket && parse_ahead(p, 1).kind == MS_T_Number)) {
      return parse_fail(p, t, parse_fmt(p, "expected the type of '%S' after its name, e.g. %S Int", n, n));
    }
  }
  return parse_typ(p, out);
}

MS_NODISCARD bool parse_group_names(Parser *p, MsToken *names, size_t *n) {
  *n = 1;
  size_t j = 0;
  while (parse_ahead(p, j).kind == MS_T_Comma && parse_ahead(p, j + 1).kind == MS_T_Name) {
    j += 2;
  }
  const MsTok k = (MsTok)parse_ahead(p, j).kind;
  if (!(j > 0 && k != MS_T_Comma &&
        (parse_starts_type(k) || (k == MS_T_LBracket && parse_ahead(p, j + 1).kind == MS_T_Number)))) {
    return true;
  }
  while (parse_take(p, MS_T_Comma)) {
    if (*n == MS_GROUP_MAX) {
      return parse_fail(p, parse_previous(p), ms_span_of_text("too many names share one type; split the group"));
    }
    names[(*n)++] = parse_next(p);
  }
  return true;
}

MS_NODISCARD static bool parameter(Parser *p, bool defaults, bool inferred) {
  bool moving = false, is_mutable = false, holding = false;
  MsToken name = {0};
  if (!parse_param_modes(p, false, false, &moving, &is_mutable, &holding) || !parse_member_name(p, &name)) {
    return false;
  }
  if (parse_text_is(p, name, "ref") && parse_kind(p) == MS_T_Name && parse_starts_type((MsTok)parse_ahead(p, 1).kind) &&
      p->speculative == 0) {
    MsToken next = parse_peek(p);
    return parse_fail_fix_range(p, name, next,
                                ms_span_of_text("'ref' is not a parameter marker; a parameter is written name Type, so "
                                                "remove 'ref'"),
                                parse_text(p, next));
  }
  MsToken names[MS_GROUP_MAX];
  names[0] = name;
  size_t nnames = 1;
  if (!parse_group_names(p, names, &nnames)) {
    return false;
  }
  MsTypeRef *ty = NULL;
  MsExpr *def = NULL;
  bool implied = false;
  if ((!inferred || parse_kind(p) == MS_T_Colon || parse_starts_type(parse_kind(p))) &&
      !parse_name_type(p, names[nnames - 1], &ty)) {
    return false;
  }
  const size_t def_at = p->at;
  const bool has_default = parse_kind(p) == MS_T_Assign;
  if (parse_take(p, MS_T_Assign)) {
    if (!defaults) {
      return parse_fail(p, parse_previous(p),
                        ms_span_of_text("function types and case payloads cannot have defaults; put the default "
                                        "on a named function parameter or a type field instead"));
    }
    if (!parse_expression(p, 0, &def)) {
      return false;
    }
  } else if (defaults && ty != NULL) {
    def = parse_implicit_none(p, ty);
    implied = def != NULL;
  }
  const size_t end = p->at;
  for (size_t i = 0; i < nnames; i++) {
    const bool is_last = i + 1 == nnames;
    MsTypeRef *own_ty = is_last || ty == NULL ? ty : parse_copy_type(p, ty);
    MsExpr *own_def = def;
    bool own_implied = implied;
    if (!is_last) {
      if (has_default) {
        p->at = def_at + 1;
        if (!parse_expression(p, 0, &own_def)) {
          return false;
        }
      } else if (defaults && own_ty != NULL) {
        own_def = parse_implicit_none(p, own_ty);
        own_implied = own_def != NULL;
      }
    }
    MsParam *param = parse_mk_param(p, names[i].pos, parse_sym(p, names[i]), own_ty, own_def, is_mutable, moving);
    param->implied_default = own_implied;
    param->holding = holding;
    parse_push_ptr(p, param);
  }
  p->at = end;
  return true;
}

MS_NODISCARD bool parse_parameters_variadic(Parser *p, bool defaults, bool inferred, MsParams *out, bool *variadic) {
  if (!parse_need(p, MS_T_LParen)) {
    return false;
  }
  MsParams params = {NULL, 0};
  if (parse_take(p, MS_T_RParen)) {
    *out = params;
    return true;
  }
  size_t m = parse_mark(p);
  for (;;) {
    if (variadic != NULL && parse_kind(p) == MS_T_Ellipsis) {
      if (parse_mark(p) == m) {
        return parse_fail(p, parse_peek(p), ms_span_of_text("a variadic extern fn needs a named parameter before `...`"));
      }
      p->at++;
      *variadic = true;
      (void)parse_take(p, MS_T_Comma);
      break;
    }
    if (!parameter(p, defaults, inferred)) {
      return false;
    }
    if (parse_list_stop(p, MS_T_RParen)) {
      break;
    }
  }
  if (!parse_need(p, MS_T_RParen)) {
    return false;
  }
  params.ptr = parse_finish(p, m, &params.len, sizeof(void *), _Alignof(void *));
  *out = params;
  return true;
}

MS_NODISCARD bool parse_parameters(Parser *p, bool defaults, bool inferred, MsParams *out) {
  return parse_parameters_variadic(p, defaults, inferred, out, NULL);
}
