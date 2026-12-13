/* Owns type syntax, parameter lists, and top-level declarations. */
#include "compiler/syntax/parse_internal.h"

/* ---- types and parameters ---- */

static MsTypeRef *copy_type(Parser *p, const MsTypeRef *t);
MS_NODISCARD static bool named_type(Parser *p, MsTypeRef **out);

MsTypeRefs parse_copy_types(Parser *p, MsTypeRefs types) {
  MsTypeRefs out = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, types.len ? types.len : 1), types.len};
  for (uint32_t i = 0; i < types.len; i++) out.ptr[i] = copy_type(p, types.ptr[i]);
  return out;
}

static MsTypeRef *copy_type(Parser *p, const MsTypeRef *t) {
  MsTypeRef *c = MS_ARENA_NEW(p->arena, MsTypeRef);
  *c = *t;
  c->id = parse_new_id(p);
  if (t->kind == MS_TYPE_NAMED) {
    c->args = parse_copy_types(p, t->args);
  } else if (t->kind == MS_TYPE_ARRAY) {
    c->args = parse_copy_types(p, t->args);
    c->result = copy_type(p, t->result);
  } else {
    c->params.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsParam *, t->params.len ? t->params.len : 1);
    for (uint32_t i = 0; i < t->params.len; i++) {
      const MsParam *q = t->params.ptr[i];
      MsParam *m = MS_ARENA_NEW(p->arena, MsParam);
      *m = *q;
      m->id = parse_new_id(p);
      m->ty = q->ty != NULL ? copy_type(p, q->ty) : NULL;
      c->params.ptr[i] = m;
    }
    c->result = copy_type(p, t->result);
  }
  return c;
}

MS_NODISCARD bool parse_array_type(Parser *p, MsToken name, MsTypeRef **out) {
  const bool simd = ms_span_is_text(parse_text(p, name), "Simd");
  MsTypeRef *elem = NULL;
  MsToken len_tok = {0};
  if (!parse_need(p, MS_T_LBracket) || !parse_typ(p, &elem)) return false;
  if (parse_take(p, MS_T_RBracket)) {
    MsTypeRefs args = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, 1), 1};
    args.ptr[0] = elem;
    *out = parse_mk_named_type(p, name.pos, parse_sym(p, name), args);
    return true;
  }
  if (!parse_need(p, MS_T_Comma)) return false;
  MsTypeRef *t = MS_ARENA_NEW(p->arena, MsTypeRef);
  if (parse_kind(p) == MS_T_Name) {
    MsTypeRef *param = NULL;
    if (!named_type(p, &param) || !parse_need(p, MS_T_RBracket)) return false;
    MsTypeRefs size = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, 1), 1};
    size.ptr[0] = param;
    *t = (MsTypeRef){.id = parse_new_id(p), .pos = name.pos, .kind = MS_TYPE_ARRAY, .args = size, .result = elem, .simd = simd};
    *out = t;
    return true;
  }
  if (!parse_need_token(p, MS_T_Number, &len_tok)) return false;
  uint64_t len = 0;
  const MsSpan text = parse_text(p, len_tok);
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '_') continue;
    if (text.ptr[i] < '0' || text.ptr[i] > '9')
      return parse_fail(p, len_tok, ms_span_of_text("fixed-size array length must be a decimal integer"));
    len = len * 10u + (uint64_t)(text.ptr[i] - '0');
    if (len > 1000000u)
      return parse_fail(p, len_tok, ms_span_of_text("fixed-size array length exceeds maximum (1000000)"));
  }
  if (!parse_need(p, MS_T_RBracket)) return false;
  *t = (MsTypeRef){.id = parse_new_id(p), .pos = name.pos, .kind = MS_TYPE_ARRAY, .array_len = (uint32_t)len, .result = elem, .simd = simd};
  *out = t;
  return true;
}

MS_NODISCARD static bool named_type(Parser *p, MsTypeRef **out) {
  MsToken name = {0};
  if (!parse_need_token(p, MS_T_Name, &name)) return false;
  MsName full = parse_sym(p, name);
  if (parse_kind(p) == MS_T_Dot) {
    size_t bm = p->bytes->len;
    parse_bytes_append(p, ms_names_span(p->names, full));
    while (parse_take(p, MS_T_Dot)) {
      parse_bytes_byte(p, '.');
      MsToken part = {0};
      if (!parse_need_token(p, MS_T_Name, &part)) return false;
      parse_bytes_append(p, parse_text(p, part));
    }
    full = ms_names_intern(p->names, parse_bytes_since(p, bm));
    p->bytes->len = bm;
  }
  MsTypeRefs args = {NULL, 0};
  MsSpan full_s = ms_names_span(p->names, full);
  if (parse_kind(p) == MS_T_LBracket) {
    if (p->speculative == 0 && ms_span_is_text(full_s, "Callable"))
      return parse_fail(p, parse_peek(p), parse_fmt(p, "there is no %S[...] type; a function type is written fn(Int) Int: parameter types in parentheses, then the result type", full_s));
    if (p->speculative == 0 && ms_span_is_text(full_s, "Result"))
      return parse_fail(p, name, ms_span_of_text("there is no Result[...] spelling; write T! instead, e.g. Int! or (fn(Int) Int)! (the failure is always Error)"));
    if (p->speculative == 0 && ms_span_is_text(full_s, "Nullable"))
      return parse_fail(p, parse_peek(p), ms_span_of_text("there is no Nullable[T] spelling; write T? instead, e.g. Int? or (fn(Int) Int)?"));
    if (ms_span_is_text(full_s, "Array") || ms_span_is_text(full_s, "Simd"))
      return parse_array_type(p, name, out);
    p->at++;
    if ((p->speculative > 0 && !parse_type_bracket(p, p->at - 1)) || !parse_type_args(p, &args)) return false;
  }
  MsToken lt = parse_peek(p);
  if (lt.kind == MS_T_Lt && p->speculative == 0 && lt.pos.offset == parse_previous(p).end.offset && args.len == 0)
    return parse_fail(p, lt, parse_fmt(p, "type arguments use square brackets, not angle brackets; write %S[T] instead of %S<T>", full_s, full_s));
  *out = parse_mk_named_type(p, name.pos, full, args);
  return true;
}

MS_NODISCARD bool parse_type_args(Parser *p, MsTypeRefs *out) {
  size_t m = parse_mark(p);
  for (;;) {
    MsTypeRef *el = NULL;
    if (!parse_typ(p, &el)) return false;
    parse_push_ptr(p, el);
    if (parse_list_stop(p, MS_T_RBracket)) break;
  }
  if (!parse_need(p, MS_T_RBracket)) return false;
  out->ptr = parse_finish(p, m, &out->len, sizeof(void *), _Alignof(void *));
  return true;
}

MS_NODISCARD bool parse_result_type(Parser *p, MsTypeRef **out) {
  MsToken t = parse_peek(p);
  if (t.kind == MS_T_Arrow)
    return parse_fail_fix(p, t, ms_span_of_text("result types follow the parameter list without an arrow; remove '->', e.g. fn f() Void { ... }"), ms_span_of_text(""));
  if (t.kind == MS_T_Colon || t.kind == MS_T_FatArrow || t.kind == MS_T_Newline || t.kind == MS_T_BlockOpen)
    return p->speculative > 0 ? false : parse_fail(p, t, ms_span_of_text("every fn declares its result type after the parameter list, e.g. fn f() Void { ... } (Void when it returns nothing)"));
  return parse_typ(p, out);
}

MS_NODISCARD static bool type_suffix(Parser *p, MsTypeRef *t, size_t lo, MsTypeRef **out) {
  for (;;) {
    const char *name;
    if (parse_take(p, MS_T_Question)) {
      name = "Nullable";
    } else if (parse_take(p, MS_T_Bang)) {
      MsToken bang = parse_previous(p), nx = parse_peek(p);
      if (nx.kind == MS_T_Name && nx.lo == bang.hi) {
        MsTypeRef *error;
        if (!named_type(p, &error)) return false;
        if (p->speculative == 0) {
          if (error->args.len != 0 || !ms_span_is_text(ms_names_span(p->names, error->name), "Error"))
            return parse_fail(p, nx, parse_fmt(p, "a result's failure is always Error; write %S and return error(Error(\"...\"))", ms_span_of(p->source.ptr + lo, bang.hi - lo)));
          offset_list_push(p->redundant_error, (MsOffsetRange){(uint32_t)nx.lo, (uint32_t)nx.hi});
        }
      }
      name = "Result";
    } else {
      *out = t;
      return true;
    }
    MsTypeRefs args = {MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, 1), 1};
    args.ptr[0] = t;
    t = parse_mk_named_type(p, t->pos, parse_intern(p, name), args);
  }
}

bool parse_take_word(Parser *p, const char *word, const MsTok *nexts, size_t n) {
  MsToken t = parse_peek(p);
  if (t.kind != MS_T_Name || !parse_text_is(p, t, word)) return false;
  MsTok k = (MsTok)parse_ahead(p, 1).kind;
  for (size_t i = 0; i < n; i++) if (nexts[i] == k) { p->at++; return true; }
  return false;
}

MS_NODISCARD static bool param_modes(Parser *p, bool allow_fn, bool method_msg, bool *moving, bool *is_mutable, bool *holding) {
  static const MsTok move_toks[] = {MS_T_Var, MS_T_Name, MS_T_Fn};
  static const MsTok hold_toks[] = {MS_T_Name, MS_T_Fn, MS_T_Amp};
  bool m = parse_take_word(p, "move", move_toks, allow_fn ? 3 : 2), v = parse_take(p, MS_T_Var);
  if (m && v)
    return parse_fail(p, parse_previous(p), ms_span_of_text(method_msg
        ? "a method either takes its receiver with `move` or changes it with `var`, not both"
        : "a parameter is either `move` (the callee takes it) or `var` (the callee changes it in place), not both"));
  bool h = parse_take_word(p, "hold", hold_toks, allow_fn ? 3 : 1);
  if (h && m)
    return parse_fail(p, parse_previous(p), ms_span_of_text(method_msg
        ? "a method either takes its receiver with `move` or lets the result keep using it with `hold`, not both"
        : "a parameter is either `move` (the callee takes it) or `hold` (the result keeps using it), not both"));
  *moving = m; *is_mutable = v; *holding = h;
  return true;
}

static bool take_borrow_mark(Parser *p, MsTypeRef *ty) {
  while (ty != NULL && !ty->is_ref && ty->kind == MS_TYPE_NAMED && ty->args.len == 1 &&
         (ty->name == parse_intern(p, "Nullable") || ty->name == parse_intern(p, "Result"))) {
    if (ty->args.ptr[0]->is_ref) { ty->args.ptr[0]->is_ref = false; return true; }
    ty = ty->args.ptr[0];
  }
  if (ty == NULL || !ty->is_ref) return false;
  ty->is_ref = false;
  return true;
}

static bool param_mode(Parser *p, MsToken at, MsTypeRef *ty, bool written_move, bool is_mutable, bool holding, bool takes,
                       bool *moving, bool *borrowing) {
  const bool borrows = take_borrow_mark(p, ty);
  *borrowing = borrows;
  *moving = false;
  if ((ty != NULL && ty->kind == MS_TYPE_FN) || (written_move && p->extern_params)) { *moving = written_move; return true; }
  if (written_move)
    return parse_fail(p, at, ms_span_of_text("a parameter takes its argument unless it is `&T` (borrowed) or `var` (changed in place), so delete `move`; `move` stays on a method that consumes its receiver"));
  if (is_mutable) {
    if (!borrows) return parse_fail(p, at, ms_span_of_text("`var` borrows the argument to change it, so write `var x &T`"));
    return takes || p->extern_params ? true : parse_fail(p, at, ms_span_of_text("only a function parameter is written `&T`; a field or case payload holds its value"));
  }
  if (borrows && !takes)
    return parse_fail(p, at, ms_span_of_text("only a function parameter is written `&T`; a field or case payload holds its value"));
  if (holding && takes && !borrows && !is_mutable)
    return parse_fail(p, at, ms_span_of_text("`hold` keeps a borrowed argument in the result; write `hold x &T`"));
  *moving = takes && ty != NULL && !is_mutable && !borrows;
  return true;
}

MS_NODISCARD static bool fn_type(Parser *p, MsToken first, MsTypeRef **out) {
  MsParams params = {NULL, 0};
  p->at++;
  if (!parse_need(p, MS_T_LParen)) return false;
  if (!parse_take(p, MS_T_RParen)) {
    size_t m = parse_mark(p);
    for (uint32_t count = 0;; count++) {
      bool moving = false, is_mutable = false, holding = false, borrowing = false;
      MsTypeRef *ty = NULL;
      MsToken at = parse_peek(p);
      if (!param_modes(p, true, false, &moving, &is_mutable, &holding) || !parse_typ(p, &ty) ||
          !param_mode(p, at, ty, moving, is_mutable, holding, true, &moving, &borrowing)) return false;
      MsParam *fp = parse_mk_param(p, ty->pos, parse_numbered_name(p, "_", count), ty, NULL, is_mutable, moving);
      fp->holding = holding; fp->borrowing = borrowing;
      parse_push_ptr(p, fp);
      if (parse_list_stop(p, MS_T_RParen)) break;
    }
    if (!parse_need(p, MS_T_RParen)) return false;
    params.ptr = parse_finish(p, m, &params.len, sizeof(void *), _Alignof(void *));
  }
  MsTypeRef *result = NULL;
  if (!parse_typ(p, &result)) return false;
  MsTypeRef *t = MS_ARENA_NEW(p->arena, MsTypeRef);
  *t = (MsTypeRef){.id = parse_new_id(p), .pos = first.pos, .kind = MS_TYPE_FN, .params = params, .result = result};
  *out = t;
  return true;
}

MS_NODISCARD bool parse_typ(Parser *p, MsTypeRef **out) {
  if (!parse_enter(p)) return false;
  MsToken first = parse_peek(p);
  MsTypeRef *t = NULL;
  bool ok = false;
  if (first.kind == MS_T_Fn) {
    ok = fn_type(p, first, &t);
  } else {
    bool is_ref = parse_take(p, MS_T_Amp);
    if (is_ref && parse_kind(p) == MS_T_Fn) {
      ok = parse_fail(p, parse_peek(p), ms_span_of_text("a function value is not written `&fn`; write `fn(...) T`, and take a function you return or store as `move`"));
    } else if (parse_take(p, MS_T_LParen)) {
      ok = parse_typ(p, &t);
      if (ok && parse_kind(p) == MS_T_Comma && p->speculative == 0)
        ok = parse_fail(p, parse_peek(p), ms_span_of_text("Manuscript has no tuples; declare a type with 'type Pair { ... }' and named fields to return several values, or use a List when the items share one type"));
      ok = ok && parse_need(p, MS_T_RParen);
    } else if (parse_kind(p) == MS_T_LBracket) {
      ok = parse_fail(p, parse_peek(p), ms_span_of_text("a fixed-size array is written Array[T, N], e.g. Array[Int16, 3], and only in extern type fields; use List[T] for a growable list"));
    } else {
      ok = named_type(p, &t);
    }
    if (ok) { t->is_ref = t->is_ref || is_ref; ok = type_suffix(p, t, first.lo + (is_ref ? 1 : 0), &t); }
  }
  if (!ok) return false;
  p->depth--;
  *out = t;
  return true;
}

static MsExpr *implicit_none(Parser *p, const MsTypeRef *t) {
  return (t->kind == MS_TYPE_NAMED && t->args.len == 1 && ms_span_is_text(ms_names_span(p->names, t->name), "Nullable"))
             ? parse_mk_name(p, t->pos, parse_intern(p, "null"))
             : NULL;
}

MS_NODISCARD static bool type_params(Parser *p, MsTypeParams *out) {
  *out = (MsTypeParams){NULL, 0};
  if (!parse_take(p, MS_T_LBracket)) return true;
  size_t m = parse_mark(p);
  const bool receiver = p->receiver_params;
  p->receiver_params = false;
  for (;;) {
    MsToken name = {0};
    const bool borrowed = receiver && parse_take(p, MS_T_Amp);
    if (!parse_need_token(p, MS_T_Name, &name)) return false;
    MsTypeRefs bounds = {NULL, 0};
    MsTypeRef *def = NULL;
    if (parse_kind(p) == MS_T_Name) {
      size_t bm = parse_mark(p);
      do {
        MsTypeRef *el = NULL;
        if (!named_type(p, &el)) return false;
        parse_push_ptr(p, el);
      } while (parse_take(p, MS_T_Amp));
      bounds.ptr = parse_finish(p, bm, &bounds.len, sizeof(void *), _Alignof(void *));
      if (parse_kind(p) == MS_T_Plus || parse_kind(p) == MS_T_And)
        return parse_fail_fix(p, parse_peek(p), ms_span_of_text("combine bounds with '&', as in T Comparable & Clonable"), ms_span_of_text("&"));
    }
    if (parse_take(p, MS_T_Assign) && !parse_typ(p, &def)) return false;
    MsTypeParam *tp = MS_ARENA_NEW(p->arena, MsTypeParam);
    *tp = (MsTypeParam){.id = parse_new_id(p), .pos = name.pos, .name = parse_sym(p, name), .bounds = bounds, .def = def, .borrowed = borrowed};
    parse_push_ptr(p, tp);
    if (parse_list_stop(p, MS_T_RBracket)) break;
  }
  if (!parse_need(p, MS_T_RBracket)) return false;
  out->ptr = parse_finish(p, m, &out->len, sizeof(void *), _Alignof(void *));
  return true;
}

MS_NODISCARD static bool member_name(Parser *p, MsToken *out) {
  MsToken t = parse_peek(p), nx = parse_ahead(p, 1);
  if (ms_tok_is_contextual((MsTok)t.kind) && (parse_starts_type((MsTok)nx.kind) || nx.kind == MS_T_Amp) && nx.pos.line == t.pos.line) {
    p->at++; *out = t; return true;
  }
  return parse_need_token(p, MS_T_Name, out);
}

MS_NODISCARD bool parse_name_type(Parser *p, MsToken name, MsTypeRef **out) {
  MsToken t = parse_peek(p);
  if (p->speculative == 0) {
    MsSpan n = parse_text(p, name);
    if (t.kind == MS_T_Var)
      return parse_fail(p, t, parse_fmt(p, "'var' goes before the parameter name, not its type; write var %S Type", n));
    if ((t.kind == MS_T_Comma || t.kind == MS_T_RParen) && n.len != 0 && n.ptr[0] >= 'A' && n.ptr[0] <= 'Z')
      return parse_fail(p, name, parse_fmt(p, "'%S' looks like a type with no name; every parameter is written name Type, e.g. value %S", n, n));
    if (t.kind == MS_T_Comma || t.kind == MS_T_RParen)
      return parse_fail(p, name, parse_fmt(p, "parameter '%S' has no type; every parameter is written name Type, e.g. %S Int", n, n));
    if (!parse_starts_type((MsTok)t.kind) && t.kind != MS_T_Amp && !(t.kind == MS_T_LBracket && parse_ahead(p, 1).kind == MS_T_Number))
      return parse_fail(p, t, parse_fmt(p, "expected the type of '%S' after its name, e.g. %S Int", n, n));
  }
  return parse_typ(p, out);
}

MS_NODISCARD static bool group_names(Parser *p, MsToken *names, size_t *n) {
  *n = 1;
  size_t j = 0;
  while (parse_ahead(p, j).kind == MS_T_Comma && parse_ahead(p, j + 1).kind == MS_T_Name) j += 2;
  MsTok k = (MsTok)parse_ahead(p, j).kind;
  if (!(j > 0 && k != MS_T_Comma && (parse_starts_type(k) || k == MS_T_Amp || (k == MS_T_LBracket && parse_ahead(p, j + 1).kind == MS_T_Number))))
    return true;
  while (parse_take(p, MS_T_Comma)) {
    if (*n == MS_GROUP_MAX) return parse_fail(p, parse_previous(p), ms_span_of_text("too many names share one type; split the group"));
    names[(*n)++] = parse_next(p);
  }
  return true;
}

MS_NODISCARD static bool parameter(Parser *p, bool defaults, bool inferred) {
  bool moving = false, is_mutable = false, holding = false, borrowing = false;
  MsToken names[MS_GROUP_MAX], at = parse_peek(p);
  size_t nnames = 1;
  if (!param_modes(p, false, false, &moving, &is_mutable, &holding) || !member_name(p, &names[0]) || !group_names(p, names, &nnames))
    return false;
  MsTypeRef *ty = NULL;
  MsExpr *def = NULL;
  bool implied = false;
  if ((!inferred || parse_kind(p) == MS_T_Colon || parse_kind(p) == MS_T_Amp || parse_starts_type(parse_kind(p))) &&
      !parse_name_type(p, names[nnames - 1], &ty)) return false;
  if (!param_mode(p, at, ty, moving, is_mutable, holding, defaults && !p->extern_params, &moving, &borrowing)) return false;
  const size_t def_at = p->at;
  const bool has_default = parse_kind(p) == MS_T_Assign;
  if (parse_take(p, MS_T_Assign)) {
    if (!defaults)
      return parse_fail(p, parse_previous(p), ms_span_of_text("function types and case payloads cannot have defaults; put the default on a named function parameter or a type field instead"));
    if (!parse_expression(p, 0, &def)) return false;
  } else if (defaults && ty != NULL) {
    def = implicit_none(p, ty);
    implied = def != NULL;
  }
  const size_t end = p->at;
  for (size_t i = 0; i < nnames; i++) {
    const bool is_last = i + 1 == nnames;
    MsTypeRef *own_ty = is_last || ty == NULL ? ty : copy_type(p, ty);
    MsExpr *own_def = def;
    bool own_implied = implied;
    if (!is_last) {
      if (has_default) { p->at = def_at + 1; if (!parse_expression(p, 0, &own_def)) return false; }
      else if (defaults && own_ty != NULL) { own_def = implicit_none(p, own_ty); own_implied = own_def != NULL; }
    }
    MsParam *param = parse_mk_param(p, names[i].pos, parse_sym(p, names[i]), own_ty, own_def, is_mutable, moving);
    param->implied_default = own_implied; param->holding = holding; param->borrowing = borrowing;
    parse_push_ptr(p, param);
  }
  p->at = end;
  return true;
}

MS_NODISCARD static bool parameters_variadic(Parser *p, bool defaults, bool inferred, MsParams *out, bool *variadic) {
  if (!parse_need(p, MS_T_LParen)) return false;
  *out = (MsParams){NULL, 0};
  if (parse_take(p, MS_T_RParen)) return true;
  size_t m = parse_mark(p);
  for (;;) {
    if (variadic != NULL && parse_kind(p) == MS_T_Ellipsis) {
      if (parse_mark(p) == m) return parse_fail(p, parse_peek(p), ms_span_of_text("a variadic extern fn needs a named parameter before `...`"));
      p->at++; *variadic = true; (void)parse_take(p, MS_T_Comma); break;
    }
    if (!parameter(p, defaults, inferred)) return false;
    if (parse_list_stop(p, MS_T_RParen)) break;
  }
  if (!parse_need(p, MS_T_RParen)) return false;
  out->ptr = parse_finish(p, m, &out->len, sizeof(void *), _Alignof(void *));
  return true;
}

MS_NODISCARD bool parse_parameters(Parser *p, bool defaults, bool inferred, MsParams *out) {
  return parameters_variadic(p, defaults, inferred, out, NULL);
}

/* ---- declaration pieces ---- */

static bool parse_positive_i64(MsSpan s, int64_t *out) {
  if (s.len == 0) return false;
  uint64_t v = 0;
  for (uint32_t i = 0; i < s.len; i++) {
    if (!ms_ascii_is_digit(s.ptr[i]) || v > (UINT64_MAX - (uint64_t)(s.ptr[i] - '0')) / 10) return false;
    v = v * 10 + (uint64_t)(s.ptr[i] - '0');
  }
  if (v == 0 || v > (uint64_t)INT64_MAX) return false;
  *out = (int64_t)v;
  return true;
}

static MsDecl *new_decl(Parser *p, MsPos pos, MsDeclKind k) {
  MsDecl *d = MS_ARENA_NEW(p->arena, MsDecl);
  *d = (MsDecl){.id = parse_new_id(p), .pos = pos, .kind = (uint8_t)k};
  return d;
}

MS_NODISCARD static bool fn_header(Parser *p, bool take_name, bool generics, MsToken *name, MsTypeParams *tps,
                                   MsParams *params, MsTypeRef **result, bool *variadic) {
  *tps = (MsTypeParams){NULL, 0};
  if (take_name && !parse_need_token(p, MS_T_Name, name)) return false;
  if (generics && !type_params(p, tps)) return false;
  return parameters_variadic(p, true, false, params, variadic) && parse_result_type(p, result);
}

MS_NODISCARD static bool method_signature(Parser *p, MsToken name, bool generics, bool body, bool mutating,
                                          MsPos var_at, MsMethod **out) {
  MsTypeParams tps = {0};
  MsParams params = {0};
  MsTypeRef *result = NULL;
  MsStmts stmts = {NULL, 0};
  if (!fn_header(p, false, generics, &name, &tps, &params, &result, NULL) ||
      (body && !parse_statement_suite(p, false, true, &stmts))) return false;
  MsMethod *m = MS_ARENA_NEW(p->arena, MsMethod);
  *m = (MsMethod){.id = parse_new_id(p), .pos = name.pos, .var_at = var_at,
                  .func = {.name = parse_sym(p, name), .type_params = tps, .params = params, .result = result, .body = stmts,
                           .lazy = body && p->has_skipped ? p->skipped : (MsBodyRange){0}, .deferred = body && p->has_skipped},
                  .mutating = mutating};
  *out = m;
  return true;
}

MS_NODISCARD static bool test_declaration(Parser *p, MsToken token, bool bench, MsDecl **out) {
  p->at++;
  MsToken name = {0};
  MsSpan plain = {0};
  if (!parse_need_token(p, MS_T_String, &name) ||
      !parse_plain_string(p, name, bench ? "bench names" : "test names",
                          bench ? "bench names cannot interpolate; use plain text, e.g. bench \"sums a list\":"
                                : "test names cannot interpolate; use plain text, e.g. test \"adds numbers\":", &plain))
    return false;
  int64_t per = 1;
  if (bench && parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "per")) {
    p->at++;
    MsToken count = {0};
    if (!parse_need_token(p, MS_T_Number, &count)) return false;
    if (!parse_positive_i64(parse_text(p, count), &per))
      return parse_fail(p, count, ms_span_of_text("'per' takes a positive whole number of operations, e.g. bench \"sums a list\" per 1000:"));
  }
  MsStmts body = {0};
  p->bench_suite = bench;
  if (!parse_statement_suite(p, false, false, &body)) return false;
  MsDecl *d = new_decl(p, token.pos, MS_D_TEST);
  d->u.test.name = plain; d->u.test.body = body; d->u.test.bench = bench; d->u.test.per = per;
  *out = d;
  return true;
}

static bool receiver_method_ahead(const Parser *p) {
  size_t at = 1;
  if (parse_ahead(p, at).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, at), "move") &&
      (parse_ahead(p, at + 1).kind == MS_T_Name || parse_ahead(p, at + 1).kind == MS_T_Var)) at++;
  if (parse_ahead(p, at).kind == MS_T_Var) at++;
  if (parse_ahead(p, at).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, at), "hold") &&
      parse_ahead(p, at + 1).kind == MS_T_Name) at++;
  if (parse_ahead(p, at).kind != MS_T_Name) return false;
  at++;
  if (parse_ahead(p, at).kind == MS_T_LBracket && p->at + at < p->ntokens)
    return parse_balanced_followed_by(p, p->at + at, MS_T_Dot);
  return parse_ahead(p, at).kind == MS_T_Dot;
}

static bool at_move_fn(const Parser *p) {
  return parse_kind(p) == MS_T_Name &&
         (parse_text_is(p, parse_peek(p), "move") || parse_text_is(p, parse_peek(p), "hold")) &&
         parse_ahead(p, 1).kind == MS_T_Fn;
}

static bool report_misplaced_member(Parser *p, MsToken token) {
  MsToken next = parse_ahead(p, 1);
  if (token.kind == MS_T_Type && parse_kind(p) == MS_T_Name &&
      ((next.kind == MS_T_LParen && next.lo == parse_peek(p).hi) ||
       next.kind == MS_T_Newline || next.kind == MS_T_BlockClose || next.kind == MS_T_Eof))
    return !parse_fail(p, token, ms_span_of_text("a type declared with 'type' cannot contain enum variants; declare them with 'enum'"));
  if (token.kind == MS_T_Enum && parse_kind(p) != MS_T_Name)
    return !parse_fail(p, parse_peek(p), ms_span_of_text("an enum contains only variants; write 'Name' or 'Name(field Type)', use 'type' for type fields, and write methods after the enum as 'fn Name.method(...)'"));
  if (token.kind == MS_T_Interface && !at_move_fn(p) && parse_kind(p) != MS_T_Fn && parse_kind(p) != MS_T_Var)
    return !parse_fail(p, parse_peek(p), ms_span_of_text("an interface contains only operation signatures; write 'fn name(...) Type' and write each method body beside the type that provides it, as 'fn Type.name(...)'"));
  return false;
}

MS_NODISCARD static bool enum_variant(Parser *p) {
  MsToken cname = {0};
  if (!parse_need_token(p, MS_T_Name, &cname)) return false;
  MsParams payload = {NULL, 0};
  if (parse_kind(p) == MS_T_LParen) {
    if (!parse_parameters(p, false, false, &payload)) return false;
    for (uint32_t i = 0; i < payload.len; i++) {
      if (payload.ptr[i]->is_mutable)
        return parse_fail(p, parse_previous(p), ms_span_of_text("case payload fields cannot be 'var'; mutability belongs to the binding that holds the value"));
    }
    if (payload.len == 0) {
      MsSpan n = parse_text(p, cname);
      return parse_fail(p, cname, parse_fmt(p, "payloadless variants omit parentheses; write '%S' instead of '%S()'", n, n));
    }
  }
  if (parse_kind(p) == MS_T_Colon)
    return parse_fail(p, parse_peek(p), ms_span_of_text("enum variants have no field or method bodies; write 'Name' or 'Name(field: Type)', use 'type' for type fields, and write methods after the enum as 'fn Name.method(...)'"));
  if (parse_kind(p) == MS_T_Assign)
    return parse_fail(p, parse_peek(p), ms_span_of_text("enum variants cannot have defaults; write 'Name' or 'Name(field Type)' and supply payload values when constructing a variant"));
  MsCase *c = MS_ARENA_NEW(p->arena, MsCase);
  *c = (MsCase){.id = parse_new_id(p), .pos = cname.pos, .name = parse_sym(p, cname), .fields = payload};
  parse_push_ptr(p, c);
  return parse_end(p);
}

MS_NODISCARD static bool member_signature(Parser *p, MsToken token, MsName name, MsTypeParams tps) {
  bool consuming = parse_take_word(p, "move", (const MsTok[]){MS_T_Fn}, 1);
  bool mutating = parse_take(p, MS_T_Var);
  bool holding = !consuming && parse_take_word(p, "hold", (const MsTok[]){MS_T_Fn}, 1);
  MsToken fn_token = {0};
  if (!parse_need_token(p, MS_T_Fn, &fn_token)) return false;
  if (token.kind == MS_T_Type) {
    MsStrBuild names = ms_strbuild_new();
    if (tps.len != 0) {
      ms_strbuild_append_byte(&names, '[');
      for (uint32_t i = 0; i < tps.len; i++) {
        if (i > 0) ms_strbuild_append_text(&names, ", ");
        ms_strbuild_append(&names, ms_names_span(p->names, tps.ptr[i]->name));
      }
      ms_strbuild_append_byte(&names, ']');
    }
    MsSpan msg = parse_fmt(p, "a type declares only fields; write its methods after it as 'fn %S%S.name(...)'",
                           ms_names_span(p->names, name), ms_strbuild_span(&names));
    ms_strbuild_free(&names);
    return parse_fail(p, parse_previous(p), msg);
  }
  MsToken mname = {0};
  MsMethod *me = NULL;
  if (!parse_need_token(p, MS_T_Name, &mname) || !method_signature(p, mname, true, false, mutating, fn_token.pos, &me)) return false;
  me->consuming = consuming; me->holding = holding;
  if (parse_kind(p) == MS_T_BlockOpen || parse_kind(p) == MS_T_LBrace) {
    if (!parse_statement_suite(p, false, true, &me->func.body)) return false;
    me->func.lazy = p->has_skipped ? p->skipped : (MsBodyRange){0};
    me->func.deferred = p->has_skipped;
  } else if (!parse_end(p)) return false;
  parse_push_ptr(p, me);
  return true;
}

MS_NODISCARD static bool type_field(Parser *p) {
  MsToken names[MS_GROUP_MAX];
  size_t nnames = 1;
  if (!member_name(p, &names[0]) || !group_names(p, names, &nnames)) return false;
  const size_t type_at = p->at;
  size_t end = type_at;
  for (size_t i = 0; i < nnames; i++) {
    p->at = type_at;
    MsTypeRef *ty = NULL;
    if (!(parse_kind(p) == MS_T_Amp ? parse_typ(p, &ty) : parse_name_type(p, names[i], &ty))) return false;
    MsExpr *def = NULL;
    if (parse_take(p, MS_T_Assign)) { if (!parse_expression(p, 0, &def)) return false; }
    else def = implicit_none(p, ty);
    end = p->at;
    parse_push_ptr(p, parse_mk_param(p, names[i].pos, parse_sym(p, names[i]), ty, def, false, false));
  }
  p->at = end;
  return parse_end(p);
}

/* ---- top-level declarations ---- */

MS_NODISCARD static bool type_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  MsToken name_tok = {0};
  MsTypeParams tps = {0};
  if (!parse_need_token(p, MS_T_Name, &name_tok) || !type_params(p, &tps)) return false;
  MsName name = parse_sym(p, name_tok);
  if (token.kind == MS_T_Type && parse_take(p, MS_T_Assign)) {
    size_t m = parse_mark(p);
    do {
      MsTypeRef *el = NULL;
      if (!parse_typ(p, &el)) return false;
      parse_push_ptr(p, el);
    } while (parse_take(p, MS_T_Pipe));
    MsTypeRefs targets;
    targets.ptr = parse_finish(p, m, &targets.len, sizeof(void *), _Alignof(void *));
    if (!parse_end(p)) return false;
    MsDecl *d = new_decl(p, token.pos, MS_D_ALIAS);
    d->name_pos = name_tok.pos;
    d->u.alias.name = name; d->u.alias.type_params = tps; d->u.alias.targets = targets;
    *out = d;
    return true;
  }
  if (!parse_need(p, MS_T_BlockOpen)) return false;
  parse_newlines(p);
  void **items = NULL;
  uint32_t count = 0;
  if ((token.kind == MS_T_Interface || token.kind == MS_T_Type) && parse_take(p, MS_T_Ellipsis)) {
    parse_newlines(p);
    if (!parse_need(p, MS_T_BlockClose) || !parse_end(p)) return false;
  } else if (token.kind == MS_T_Enum && parse_kind(p) == MS_T_Ellipsis) {
    return parse_fail(p, parse_peek(p), ms_span_of_text("an enum must declare at least one variant; replace '...' with 'Name' or 'Name(field Type)'"));
  } else if (token.kind == MS_T_Enum && parse_kind(p) == MS_T_BlockClose) {
    return parse_fail(p, parse_peek(p), ms_span_of_text("an enum must declare at least one variant; write 'Name' or 'Name(field Type)' inside the braces"));
  } else {
    size_t m = parse_mark(p);
    while (parse_kind(p) != MS_T_BlockClose) {
      parse_newlines(p);
      if (parse_kind(p) == MS_T_BlockClose) break;
      if (report_misplaced_member(p, token)) return false;
      bool ok = token.kind == MS_T_Enum ? enum_variant(p)
                : (parse_kind(p) == MS_T_Fn || at_move_fn(p) ||
                   (parse_kind(p) == MS_T_Var &&
                    (parse_ahead(p, 1).kind == MS_T_Fn ||
                     (parse_ahead(p, 1).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, 1), "hold") && parse_ahead(p, 2).kind == MS_T_Fn))))
                      ? member_signature(p, token, name, tps)
                      : type_field(p);
      if (!ok) return false;
    }
    if (!parse_need(p, MS_T_BlockClose)) return false;
    items = parse_finish(p, m, &count, sizeof(void *), _Alignof(void *));
    if (token.kind == MS_T_Interface && count == 0)
      return parse_fail(p, token, ms_span_of_text("declaration body cannot be empty; an interface needs at least one 'fn name(...) Type' operation"));
    if (token.kind == MS_T_Enum && count == 0)
      return parse_fail(p, token, ms_span_of_text("an enum must declare at least one variant; add 'Name' or 'Name(field Type)'"));
  }
  MsDecl *d = new_decl(p, token.pos, token.kind == MS_T_Interface ? MS_D_INTERFACE : token.kind == MS_T_Enum ? MS_D_ENUM : MS_D_TYPE);
  d->name_pos = name_tok.pos;
  if (token.kind == MS_T_Interface) { d->u.iface.name = name; d->u.iface.type_params = tps; d->u.iface.methods.ptr = (MsMethod **)items; d->u.iface.methods.len = count; }
  else if (token.kind == MS_T_Enum) { d->u.enumeration.name = name; d->u.enumeration.type_params = tps; d->u.enumeration.cases.ptr = (MsCase **)items; d->u.enumeration.cases.len = count; }
  else { d->u.type.name = name; d->u.type.type_params = tps; d->u.type.fields.ptr = (MsParam **)items; d->u.type.fields.len = count; }
  *out = d;
  return true;
}

MS_NODISCARD static bool method_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  bool consuming = false, mutating = false, holding = false;
  MsToken receiver_name = {0};
  if (!param_modes(p, false, true, &consuming, &mutating, &holding) || !parse_need_token(p, MS_T_Name, &receiver_name)) return false;
  MsTypeParams bounds = {NULL, 0};
  MsTypeRefs args = {NULL, 0};
  const size_t first = parse_kind(p) == MS_T_LBracket && parse_ahead(p, 1).kind == MS_T_Amp ? 2 : 1;
  bool bounded = parse_kind(p) == MS_T_LBracket && parse_ahead(p, first).kind == MS_T_Name &&
                 (parse_ahead(p, first + 1).kind == MS_T_Name || parse_ahead(p, first + 1).kind == MS_T_Colon);
  if (bounded) {
    p->receiver_params = true;
    if (!type_params(p, &bounds)) return false;
    args.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, bounds.len ? bounds.len : 1);
    args.len = bounds.len;
    for (uint32_t i = 0; i < bounds.len; i++)
      (args.ptr[i] = parse_mk_named_type(p, bounds.ptr[i]->pos, bounds.ptr[i]->name, (MsTypeRefs){NULL, 0}))->is_ref = bounds.ptr[i]->borrowed;
  } else if (parse_take(p, MS_T_LBracket) && !parse_type_args(p, &args)) return false;
  MsTypeRef *receiver = parse_mk_named_type(p, receiver_name.pos, parse_sym(p, receiver_name), args);
  MsToken name = {0};
  MsMethod *method = NULL;
  if (!parse_need(p, MS_T_Dot) || !parse_need_token(p, MS_T_Name, &name) ||
      !method_signature(p, name, true, true, mutating, receiver_name.pos, &method)) return false;
  method->consuming = consuming; method->holding = holding; method->receiver_args = args;
  MsDecl *d = new_decl(p, token.pos, MS_D_IMPL);
  d->u.impl.receiver = receiver;
  d->u.impl.bounds = bounds;
  d->u.impl.methods.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsMethod *, 1);
  d->u.impl.methods.ptr[0] = method;
  d->u.impl.methods.len = 1;
  *out = d;
  return true;
}

MS_NODISCARD static bool fn_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  if (parse_kind(p) == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Name)
    return parse_fail(p, parse_peek(p), ms_span_of_text("'fn var' marks a method that changes its receiver, as in 'fn var Counter.add(n Int) Void { ... }'; a free function takes 'var' on the parameter instead: 'fn add(var counter Counter, n Int) Void { ... }'"));
  MsToken name = {0};
  MsTypeParams tps = {0};
  MsParams params = {0};
  MsTypeRef *result = NULL;
  MsStmts body = {0};
  p->ellipsis_body = false;
  if (!fn_header(p, true, true, &name, &tps, &params, &result, NULL) || !parse_statement_suite(p, false, true, &body)) return false;
  MsDecl *d = new_decl(p, token.pos, MS_D_FN);
  d->name_pos = name.pos;
  d->u.fn = (MsFunc){.name = parse_sym(p, name), .type_params = tps, .params = params, .result = result, .body = body,
                     .bodiless = p->ellipsis_body, .lazy = p->has_skipped ? p->skipped : (MsBodyRange){0}, .deferred = p->has_skipped};
  *out = d;
  return true;
}

MS_NODISCARD static bool extern_type_declaration(Parser *p, MsToken token, MsDecl **out) {
  bool is_packed = parse_ahead(p, 1).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, 1), "packed");
  bool is_union = !is_packed && parse_ahead(p, 1).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, 1), "union");
  size_t keyword = p->at + (is_packed ? 2 : 1);
  p->at += is_packed ? 3 : 2;
  MsToken name_tok = {0};
  MsTypeParams tps = {0};
  if (!parse_need_token(p, MS_T_Name, &name_tok) || !type_params(p, &tps)) return false;
  if (parse_kind(p) == MS_T_BlockOpen) {
    p->at = keyword;
    MsToken kw_tok = parse_peek(p);
    kw_tok.kind = MS_T_Type;
    if (!type_declaration(p, kw_tok, out)) return false;
    (*out)->pos = token.pos;
    (*out)->u.type.external = true; (*out)->u.type.packed = is_packed; (*out)->u.type.is_union = is_union;
    return true;
  }
  if (is_packed || is_union)
    return parse_fail(p, token, ms_span_of_text(is_packed ? "`extern packed type` requires a `{ ... }` body of C fields" : "`extern union` requires a `{ ... }` body of C fields"));
  if (!parse_end(p)) return false;
  MsDecl *d = new_decl(p, token.pos, MS_D_TYPE);
  d->name_pos = name_tok.pos;
  d->u.type.name = parse_sym(p, name_tok); d->u.type.type_params = tps; d->u.type.external = true;
  *out = d;
  return true;
}

MS_NODISCARD static bool extern_fn_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  MsToken name = {0};
  MsTypeParams tps = {0};
  MsParams params = {0};
  MsTypeRef *result = NULL;
  bool variadic = false;
  p->extern_params = true;
  const bool header = parse_need(p, MS_T_Fn) && fn_header(p, true, true, &name, &tps, &params, &result, &variadic);
  p->extern_params = false;
  if (!header) return false;
  if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "from"))
    return parse_fail(p, parse_peek(p), ms_span_of_text("an extern fn is called by its C name, so it takes no `from`; declare it under that name and rename it where it is imported (`import name as other`)"));
  for (uint32_t i = 0; i < params.len; i++) if (params.ptr[i]->ty != NULL && params.ptr[i]->ty->kind == MS_TYPE_FN) params.ptr[i]->moving = true;
  if (parse_kind(p) == MS_T_BlockOpen) return parse_fail(p, parse_peek(p), ms_span_of_text("an extern fn has no body; remove the braces"));
  if (!parse_end(p)) return false;
  MsDecl *d = new_decl(p, token.pos, MS_D_FN);
  d->name_pos = name.pos;
  d->u.fn = (MsFunc){.name = parse_sym(p, name), .variadic = variadic, .type_params = tps, .params = params, .result = result, .external = true};
  *out = d;
  return true;
}

MS_NODISCARD static bool constant_declaration(Parser *p, MsToken token, MsDecl **out) {
  MsToken name = {0};
  MsTypeRef *ty = NULL;
  if (!parse_need_token(p, MS_T_Name, &name) || (parse_kind(p) != MS_T_ColonAssign && !parse_name_type(p, name, &ty)) ||
      !parse_need_immutable_bind(p)) return false;
  MsPos init_pos = parse_peek(p).pos;
  MsExpr *value = NULL;
  if (!parse_expression(p, 0, &value) || !parse_end(p)) return false;
  MsDecl *d = new_decl(p, token.pos, MS_D_CONST);
  d->name_pos = name.pos;
  d->u.konst.name = parse_sym(p, name); d->u.konst.ty = ty; d->u.konst.value = value; d->u.konst.init_pos = init_pos;
  *out = d;
  return true;
}

static bool report_bad_declaration(Parser *p, MsToken token) {
  MsTok k = (MsTok)token.kind;
  if (k == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Fn)
    return parse_fail_fix_range(p, token, parse_ahead(p, 1), ms_span_of_text("a method that changes its receiver is written fn var Type.name(), with var after fn"), ms_span_of_text("fn var"));
  if (k == MS_T_Var)
    return parse_fail(p, token, ms_span_of_text("module level holds only constants (NAME := value); keep mutable state in a 'var' inside a fn, or in a field of a type"));
  if (k == MS_T_Name) {
    static const struct { const char *words[9], *rep, *advice; } rules[] = {
        {{"function", "def", "func", "fun", "sub"}, "fn", "declare a function as 'fn name(a Int) Int { ... }' with the result type after the parameters"},
        {{"class", "struct", "record", "data"}, "type", "declare a type with 'type Name { ... }' and 'field Type' lines, then add methods as 'fn Name.method(...)' after it"},
        {{"union", "variant", "sealed"}, "enum", "declare an enum with 'enum Name { ... }' and one 'Variant' or 'Variant(field Type)' line each"},
        {{"trait", "protocol", "abstract"}, "interface", "declare a contract with 'interface Name { ... }' and method signatures, then give a type methods that match it, 'fn Type.operation(...)'"},
        {{"const", "val", "final", "let"}, NULL, "write 'NAME := value' (or 'NAME: Type := value') for a module constant"},
        {{"pub", "public"}, "export", "write 'export' before the declaration to make it visible to other modules"},
        {{"use", "require", "include", "using", "from"}, "import", "imports read: import name from \"path.ms\""},
        {{"static", "private", "internal", "async", "extern", "package", "namespace", "module"}, NULL,
         "there is no such modifier; top level holds only import, fn, type, enum, interface, and test, constants (NAME := value), optionally prefixed by export"},
    };
    MsSpan w = parse_text(p, token);
    for (size_t i = 0; i < MS_COUNT_OF(rules); i++) {
      for (size_t j = 0; rules[i].words[j] != NULL; j++) {
        if (!ms_span_is_text(w, rules[i].words[j])) continue;
        MsSpan msg = parse_fmt(p, "'%S' is not a Manuscript declaration keyword; %s", w, rules[i].advice);
        if (rules[i].rep == NULL && (ms_span_is_text(w, "const") || ms_span_is_text(w, "val") || ms_span_is_text(w, "final"))) {
          MsToken name = parse_ahead(p, 1);
          if (name.kind == MS_T_Name && name.pos.line == token.pos.line) {
            for (size_t n = 2;; n++) {
              MsToken t = parse_ahead(p, n);
              if (t.pos.line != token.pos.line || t.kind == MS_T_Newline || t.kind == MS_T_Eof) break;
              if (t.kind == MS_T_Assign) {
                size_t hi = t.lo;
                while (hi > name.lo && ms_ascii_is_space(p->source.ptr[hi - 1])) hi--;
                return parse_fail_fix_range(p, token, t, msg, parse_fmt(p, "%S :=", ms_span_of(p->source.ptr + name.lo, hi - name.lo)));
              }
            }
          }
        }
        return rules[i].rep != NULL ? parse_fail_fix(p, token, msg, ms_span_of_text(rules[i].rep)) : parse_fail(p, token, msg);
      }
    }
    if (ms_span_is_text(w, "opaque")) {
      MsSpan advice = parse_ahead(p, 1).kind == MS_T_Export
                          ? parse_fmt(p, "write 'export opaque %s Name { ... }', with export first", parse_ahead(p, 2).kind == MS_T_Enum ? "enum" : "type")
                          : ms_span_of_text("'opaque' applies only to a type or enum; write 'opaque type Name { ... }' or 'opaque enum Name { ... }', optionally after 'export'");
      return parse_fail(p, token, parse_fmt(p, "misplaced 'opaque'; %S", advice));
    }
  }
  if (k == MS_T_Export)
    return parse_fail_fix(p, token, ms_span_of_text("'export' appears twice; write it once before the declaration"), ms_span_of_text(""));
  return parse_fail(p, token, parse_fmt(p, "expected a module declaration or import, found %S; top level holds only import, constants (NAME := value), fn, type, enum, interface, and test (optionally prefixed by export), so put statements inside a fn", parse_describe(p, token)));
}

MS_NODISCARD bool parse_declaration(Parser *p, MsDecl **out) {
  MsToken token = parse_peek(p);
  MsTok k = (MsTok)token.kind, next_kind = (MsTok)parse_ahead(p, 1).kind;
  if (k == MS_T_Fn) return receiver_method_ahead(p) ? method_declaration(p, token, out) : fn_declaration(p, token, out);
  if (k == MS_T_Extern) {
    MsToken next_tok = parse_ahead(p, 1);
    bool is_type_like = next_kind == MS_T_Type || (next_kind == MS_T_Name && parse_text_is(p, next_tok, "union")) ||
                        (next_kind == MS_T_Name && parse_text_is(p, next_tok, "packed") && parse_ahead(p, 2).kind == MS_T_Type);
    return is_type_like ? extern_type_declaration(p, token, out) : extern_fn_declaration(p, token, out);
  }
  if (k == MS_T_Test || (k == MS_T_Name && parse_text_is(p, token, "bench") && next_kind == MS_T_String))
    return test_declaration(p, token, k != MS_T_Test, out);
  if (k == MS_T_Type || k == MS_T_Enum || k == MS_T_Interface) return type_declaration(p, token, out);
  if (k == MS_T_Name && parse_text_is(p, token, "opaque") && (next_kind == MS_T_Type || next_kind == MS_T_Enum)) {
    p->at++;
    MsDecl *decl = NULL;
    if (!type_declaration(p, parse_peek(p), &decl)) return false;
    decl->pos = token.pos;
    if (decl->kind == MS_D_TYPE) decl->u.type.opaque = true;
    else if (decl->kind == MS_D_ENUM) decl->u.enumeration.opaque = true;
    *out = decl;
    return true;
  }
  if (k == MS_T_Name && parse_binding_ahead(p)) return constant_declaration(p, token, out);
  return report_bad_declaration(p, token);
}
