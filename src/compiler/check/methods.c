/* compiler/check/methods.c: registers a module's methods and finds the methods of a receiver. */
#include "compiler/check/methods.h"
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/check/check_internal.h"

MS_MAP_DEFINE(MsNameHeads, ms_name_heads, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)
typedef struct Pending { MsNameHeads heads; uint32_t *next; size_t first, len, cap; } Pending;
#define NO_ENTRY UINT32_MAX

typedef struct MethodCtx { Resolver resolver; MsCheckProgram *program; uint32_t module; MsTyList fresh, open; Pending pending; } MethodCtx;

static uint64_t pending_key(const MsCheckProgram *program, MsName name, MsTy receiver) { return (uint64_t)name << 32 | ms_ty_row(&program->types, receiver)->id; }

static void pending_add(Pending *pending, uint64_t key, size_t entry) {
  if (pending->len == pending->cap) {
    pending->cap = pending->cap == 0 ? 64 : pending->cap * 2;
    pending->next = ms_realloc(pending->next, pending->cap * sizeof *pending->next);
  }
  const uint32_t *head = ms_name_heads_get(&pending->heads, key);
  pending->next[entry - pending->first] = head != NULL ? *head : NO_ENTRY;
  pending->len++;
  ms_name_heads_put(&pending->heads, key, (uint32_t)entry);
}

static void report(const MethodCtx *ctx, MsPos pos, MsCode code, const char *prefix, MsName name, const char *suffix) {
  ms_check_reportf(ctx->program, ctx->module, pos, code, "%s%N%s", prefix, name, suffix);
}

static void reset_block(MethodCtx *ctx) {
  ms_name_list_truncate(&ctx->resolver.names, 0); ms_ty_list_truncate(&ctx->resolver.types, 0);
  ms_ty_list_truncate(&ctx->fresh, 0); ms_ty_list_truncate(&ctx->open, 0);
}

static void push_bounds(MethodCtx *ctx, MsTy var, MsTypeRefs bounds) {
  MsTyVariable *rec = ms_ty_variable(&ctx->program->types, var);
  for (uint32_t b = 0; b < bounds.len; b++) {
    ctx->resolver.allow_type_set = true;
    ms_ty_list_push(&rec->bounds, resolver_type(&ctx->resolver, bounds.ptr[b]));
    ctx->resolver.allow_type_set = false;
  }
}

void ms_methods_free(MsMethodList *methods) {
  for (size_t i = 0; i < methods->len; i++) ms_ty_list_free(&methods->ptr[i].variables);
  ms_method_list_free(methods);
}

/* ---- receivers ---- */

static bool declared_here(const MsCheckProgram *program, uint32_t module, MsName name) {
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
    if ((d->kind == MS_D_TYPE && d->u.type.name == name) || (d->kind == MS_D_ENUM && d->u.enumeration.name == name) ||
        (d->kind == MS_D_INTERFACE && d->u.iface.name == name)) return true;
  }
  return false;
}

static bool receiver_reported(const MsCheckProgram *program, uint32_t module, const MsDecl *impl, MsName name) {
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->ndecls && tree->decls[i] != impl; i++)
    if (tree->decls[i]->kind == MS_D_IMPL && tree->decls[i]->u.impl.receiver->name == name) return true;
  return false;
}

static MsSymbolId receiver_symbol(MethodCtx *ctx, const MsDecl *decl, bool *primitive) {
  const MsCheckProgram *program = ctx->program;
  const MsTypeRef *receiver = decl->u.impl.receiver;
  const MsSymbolId *own = ms_scope_get(&program->modules.ptr[ctx->module].scope, receiver->name);
  const MsSymbolId *imported = ms_scope_get(&program->modules.ptr[ctx->module].imports, receiver->name);
  MsSymbolId id = own != NULL ? *own : 0;
  *primitive = false;
  if (id == 0 && !ms_check_is_user_module(program, ctx->module)) {
    id = imported != NULL ? *imported : 0;
    if (id == 0 && ms_builtin_primitive(ms_check_span(program, receiver->name)) != MS_BUILTIN_NONE) { *primitive = true; return 1; }
  }
  if (id == 0 && declared_here(program, ctx->module, receiver->name)) {
    if (!receiver_reported(program, ctx->module, decl, receiver->name))
      ms_check_reportf(ctx->program, ctx->module, decl->pos, MS_CODE(3012, 1),
                       "implementation receiver must be nominal source data; declare methods on a type or enum you declare, such as 'fn Point.show() String { ... }', not on built-in or function types");
    return 0;
  }
  if (id == 0 || program->symbols.ptr[id].kind != MS_SYMBOL_TYPE) {
    report(ctx, decl->pos, MS_CHECK_TYPE, "inherent methods belong in the module that declares ", receiver->name,
           "; to add operations to another module's type, write a free function or a wrapper type");
    return 0;
  }
  return id;
}

static void append_parameter_names(const MethodCtx *ctx, const MsSymbol *sym, MsStrBuild *text) {
  const MsTypeParams params = ms_check_decl_type_params(sym->decl);
  for (uint32_t i = 0; i < params.len; i++) {
    ms_strbuild_append_text(text, i == 0 ? "[" : ", ");
    ms_strbuild_append(text, ms_check_span(ctx->program, params.ptr[i]->name));
  }
  ms_strbuild_append_text(text, params.len > 0 ? "]" : "");
}

static bool writes_name(const MsTypeRef *ref, MsName name) {
  if (ref == NULL) return false;
  if (ref->name == name && ref->args.len == 0 && ref->params.len == 0) return true;
  for (uint32_t i = 0; i < ref->args.len; i++) if (writes_name(ref->args.ptr[i], name)) return true;
  for (uint32_t i = 0; i < ref->params.len; i++) if (writes_name(ref->params.ptr[i]->ty, name)) return true;
  return writes_name(ref->result, name);
}

static void enter_form_variables(MethodCtx *ctx, const MsSymbol *sym, const MsDecl *decl) {
  MsCheckProgram *program = ctx->program;
  const MsTypeParams params = ms_check_decl_type_params(sym->decl);
  for (uint32_t i = 0; i < params.len; i++) {
    const MsTy variable = ms_check_param_variable(program, sym->module, params.ptr[i]);
    ms_ty_list_push(&ctx->fresh, variable);
    const MsTypeRef *written = i < decl->u.impl.receiver->args.len ? decl->u.impl.receiver->args.ptr[i] : NULL;
    const bool nested = written != NULL && written->args.len + written->params.len != 0 && writes_name(written, params.ptr[i]->name);
    if (written != NULL && ((written->name == params.ptr[i]->name && written->args.len == 0) || nested)) {
      ms_name_list_push(&ctx->resolver.names, params.ptr[i]->name); ms_ty_list_push(&ctx->resolver.types, variable);
    }
  }
  MsTyList shown = {0};
  const bool report_mode = ctx->resolver.report;
  ctx->resolver.report = false;
  for (uint32_t i = 0; i < params.len; i++) {
    const MsTypeRef *written = i < decl->u.impl.receiver->args.len ? decl->u.impl.receiver->args.ptr[i] : NULL;
    const bool bare = written != NULL && written->name == params.ptr[i]->name && written->args.len == 0;
    const bool named = written != NULL && !bare && !writes_name(written, params.ptr[i]->name);
    ms_ty_list_push(&shown, named ? resolver_type(&ctx->resolver, written) : ctx->fresh.ptr[i]);
    if (shown.ptr[i] == MS_TY_NONE) shown.ptr[i] = ctx->fresh.ptr[i];
  }
  ctx->resolver.report = report_mode;
  for (uint32_t i = 0; i < params.len; i++) {
    MsTyVariable *rec = ms_ty_variable(&program->types, ctx->fresh.ptr[i]);
    const MsTyVariable *declared = ms_ty_variable(&program->types, program->symbol_vars.ptr[sym->var_at + i]);
    for (size_t at = 0; at < declared->bounds.len; at++)
      ms_ty_list_push(&rec->bounds, ms_ty_subst(&program->types, declared->bounds.ptr[at], program->symbol_vars.ptr + sym->var_at, shown.ptr, params.len));
    for (uint32_t w = 0; w < decl->u.impl.bounds.len; w++)
      if (decl->u.impl.bounds.ptr[w]->name == params.ptr[i]->name) push_bounds(ctx, ctx->fresh.ptr[i], decl->u.impl.bounds.ptr[w]->bounds);
  }
  ms_ty_list_free(&shown);
}

/* ---- one method ---- */

typedef enum FormRelation { FORM_DISJOINT, FORM_OVERLAP, FORM_SAME } FormRelation;

static bool same_bounds(MsCheckProgram *program, MsTy mine, MsTy theirs, const MsTy *from, const MsTy *to, size_t count) {
  const MsTyVariable *a = ms_ty_variable(&program->types, mine), *b = ms_ty_variable(&program->types, theirs);
  if (a->bounds.len != b->bounds.len) return false;
  for (size_t i = 0; i < a->bounds.len; i++) {
    const MsTy bound = ms_ty_subst(&program->types, a->bounds.ptr[i], from, to, count);
    bool found = false;
    for (size_t at = 0; at < b->bounds.len && !found; at++) found = b->bounds.ptr[at] == bound;
    if (!found) return false;
  }
  return true;
}

/* Whether `borrow` is `&T` and `var` a variable no borrow can stand for (`List[&T]` vs `List[T Clonable]`). */
static bool borrow_excluded(MsCheckProgram *program, MsTy borrow, MsTy var) {
  const MsTyTable *types = &program->types;
  if (ms_ty_unref(types, borrow) == borrow || ms_ty_kind(types, var) != MS_TY_VARIABLE) return false;
  const MsTyVariable *rec = ms_ty_variable(&program->types, var);
  for (size_t i = 0; i < rec->bounds.len; i++) if (!ms_check_contract_only_reads(program, rec->bounds.ptr[i])) return true;
  return false;
}

static FormRelation relate_forms(MsCheckProgram *program, MsTy mine, const MsMethodEntry *other) {
  const MsTyTable *types = &program->types;
  const MsTy theirs = other->receiver;
  if (ms_ty_row(types, mine)->id != ms_ty_row(types, theirs)->id || ms_ty_arg_count(types, mine) != ms_ty_arg_count(types, theirs)) return FORM_DISJOINT;
  bool same = true; MsTyList from = {0}, to = {0};
  for (size_t i = 0; i < ms_ty_arg_count(types, mine); i++) {
    MsTy a = ms_ty_args(types, mine)[i], b = ms_ty_args(types, theirs)[i];
    if (ms_ty_unref(types, a) != a && ms_ty_unref(types, b) != b) { a = ms_ty_unref(types, a); b = ms_ty_unref(types, b); }
    if (ms_ty_kind(types, a) == MS_TY_VARIABLE && ms_ty_kind(types, b) == MS_TY_VARIABLE) {
      ms_ty_list_push(&from, a); ms_ty_list_push(&to, b);
    } else if (borrow_excluded(program, a, b) || borrow_excluded(program, b, a)) {
      ms_ty_list_free(&from); ms_ty_list_free(&to); return FORM_DISJOINT;
    } else if (a != b) {
      same = false;
      if (!ms_ty_has_variable(types, a) && !ms_ty_has_variable(types, b)) { ms_ty_list_free(&from); ms_ty_list_free(&to); return FORM_DISJOINT; }
    }
  }
  bool bounds = true;
  for (size_t i = 0; bounds && i < from.len; i++) bounds = same_bounds(program, from.ptr[i], to.ptr[i], from.ptr, to.ptr, from.len);
  ms_ty_list_free(&from); ms_ty_list_free(&to);
  return !bounds ? FORM_DISJOINT : (same ? FORM_SAME : FORM_OVERLAP);
}

static FormRelation relate_entry(MsCheckProgram *program, MsTy receiver, const MsMethodEntry *entry, FormRelation best) {
  const FormRelation rel = entry->receiver == receiver ? FORM_SAME : relate_forms(program, receiver, entry);
  return rel > best ? rel : best;
}

static FormRelation earlier_form(MethodCtx *ctx, MsTy receiver, MsName name) {
  MsCheckProgram *program = ctx->program;
  FormRelation result = FORM_DISJOINT;
  const MsMethodKeyList *named = &program->method_index.by_name;
  for (size_t slot = ms_method_key_lower_bound(named, name); slot < named->len && named->ptr[slot].key == name; slot++) {
    const MsMethodEntry *entry = &program->methods.ptr[named->ptr[slot].entry];
    if (entry->module == ctx->module && ms_ty_row(&program->types, entry->receiver)->id == ms_ty_row(&program->types, receiver)->id)
      result = relate_entry(program, receiver, entry, result);
  }
  const uint32_t *head = ms_name_heads_get(&ctx->pending.heads, pending_key(program, name, receiver));
  for (uint32_t entry = head != NULL ? *head : NO_ENTRY; entry != NO_ENTRY; entry = ctx->pending.next[entry - ctx->pending.first])
    result = relate_entry(program, receiver, &program->methods.ptr[entry], result);
  return result;
}

static void enter_own_variables(MethodCtx *ctx, const MsMethod *method, MsTyList *own) {
  MsCheckProgram *program = ctx->program;
  for (uint32_t i = 0; i < method->func.type_params.len; i++) {
    const MsTypeParam *p = method->func.type_params.ptr[i];
    for (size_t at = 0; at < ctx->resolver.names.len; at++)
      if (ctx->resolver.names.ptr[at] == p->name) {
        report(ctx, p->pos, MS_CODE(3000, 18), "type parameter ", p->name, " shadows a type parameter of the receiver type; choose a different name");
        break;
      }
    if (ms_check_is_user_module(program, ctx->module) && ms_check_intrinsic_type_param(program, p->name)) ms_check_report_type_param(program, ctx->module, p);
    const MsTy variable = ms_check_param_variable(program, ctx->module, p);
    ms_ty_list_push(own, variable); ms_name_list_push(&ctx->resolver.names, p->name); ms_ty_list_push(&ctx->resolver.types, variable);
  }
  for (uint32_t i = 0; i < method->func.type_params.len; i++) {
    const MsTypeParam *p = method->func.type_params.ptr[i];
    push_bounds(ctx, own->ptr[i], p->bounds);
    if (p->def != NULL) ms_ty_variable(&program->types, own->ptr[i])->default_ty = resolver_type(&ctx->resolver, p->def);
  }
}

enum { MAX_METHOD_VARIABLES = 16 };

static void add_methods(MethodCtx *ctx, const MsDecl *decl, MsTy receiver) {
  MsCheckProgram *program = ctx->program; Resolver *resolver = &ctx->resolver;
  const size_t form_mark = resolver->names.len;
  resolver->self = receiver;
  for (uint32_t i = 0; i < decl->u.impl.methods.len; i++) {
    const MsMethod *method = decl->u.impl.methods.ptr[i];
    MsTyList own = {0};
    enter_own_variables(ctx, method, &own);
    const MsTy sig = resolver_function(resolver, method->func.params, method->func.result);
    const FormRelation relation = earlier_form(ctx, receiver, method->func.name);
    if (relation == FORM_SAME) report(ctx, method->pos, MS_CHECK_TYPE, "duplicate operation ", method->func.name, "; rename or remove one of them");
    else if (relation == FORM_OVERLAP)
      ms_check_reportf(program, ctx->module, method->pos, MS_CODE(3010, 1),
                       "duplicate or overlapping implementation of %N on %N: another receiver form of the same type could match the same application",
                       method->func.name, ms_ty_row(&program->types, receiver)->name);
    if (ctx->open.len + own.len > MAX_METHOD_VARIABLES && ctx->resolver.report)
      ms_check_reportf(program, ctx->module, method->pos, MS_CODE(3000, 18),
                       "a method takes at most 16 type parameters, its receiver's included; group related ones into a record type");
    if (method->consuming && ms_check_name_is(program, method->func.name, "close") && sig != MS_TY_NONE && !ms_check_close_shape(program, sig))
      ms_check_reportf(program, ctx->module, method->pos, MS_CHECK_TYPE,
                       "`fn move %T.close` must be `close() Void!`: only that shape is closed at scope end, so this one would never run; return `ok()` when release cannot fail", receiver);
    MsMethodEntry entry = {.name = method->func.name, .receiver = receiver, .ty = sig, .module = ctx->module, .source = method, .shared = (uint32_t)ctx->open.len};
    ms_ty_list_reserve(&entry.variables, ctx->open.len + own.len);
    for (size_t at = 0; at < ctx->open.len; at++) ms_ty_list_push(&entry.variables, ctx->open.ptr[at]);
    for (size_t at = 0; at < own.len; at++) ms_ty_list_push(&entry.variables, own.ptr[at]);
    ms_method_list_push(&program->methods, entry);
    pending_add(&ctx->pending, pending_key(program, method->func.name, receiver), program->methods.len - 1);
    ms_ty_list_free(&own);
    ms_name_list_truncate(&resolver->names, form_mark); ms_ty_list_truncate(&resolver->types, form_mark);
  }
}

static MsTy set_receiver(MethodCtx *ctx, MsTy set, const MsTyList *members) {
  MsCheckProgram *program = ctx->program;
  const MsTy self = ms_ty_variable_new(&program->types, ms_check_intern(program, "Self"), ms_check_unique_id(program, "var"));
  ms_ty_list_push(&ctx->fresh, self); ms_ty_list_push(&ctx->open, self);
  MsTyVariable *rec = ms_ty_variable(&program->types, self);
  ms_ty_list_push(&rec->bounds, set);
  static const char *const CONTRACTS[] = {"Comparable", "Equal", "Hashable", "Clonable", "Data"};
  for (size_t i = 0; i < MS_COUNT_OF(CONTRACTS); i++) {
    const MsSymbolId sym = resolver_prelude_symbol(program, ms_check_intern(program, CONTRACTS[i]));
    bool all = sym != 0 && program->symbols.ptr[sym].ty != MS_TY_NONE;
    for (size_t at = 0; all && at < members->len; at++) all = ms_check_implements(program, members->ptr[at], program->symbols.ptr[sym].ty);
    if (all) ms_ty_list_push(&rec->bounds, program->symbols.ptr[sym].ty);
  }
  return self;
}

static bool add_set_block(MethodCtx *ctx, const MsDecl *decl) {
  MsCheckProgram *program = ctx->program;
  const MsSymbolId *own = ms_scope_get(&program->modules.ptr[ctx->module].scope, decl->u.impl.receiver->name);
  if (own == NULL || program->symbols.ptr[*own].kind != MS_SYMBOL_ALIAS || decl->u.impl.receiver->args.len != 0) return false;
  const MsDecl *alias = program->symbols.ptr[*own].decl;
  if (alias->u.alias.type_params.len != 0 || alias->u.alias.targets.len < 2) return false;
  reset_block(ctx);
  MsTyList members = {0};
  for (uint32_t i = 0; i < alias->u.alias.targets.len; i++) {
    ctx->resolver.allow_type_set = true;
    const MsTy member = resolver_type(&ctx->resolver, alias->u.alias.targets.ptr[i]);
    ctx->resolver.allow_type_set = false;
    if (member != MS_TY_NONE) ms_ty_list_push(&members, member);
  }
  ctx->resolver.allow_type_set = true;
  const MsTy set = resolver_type(&ctx->resolver, decl->u.impl.receiver);
  ctx->resolver.allow_type_set = false;
  if (set != MS_TY_NONE && ms_ty_is(&program->types, set, MS_BUILTIN_TypeSet) && members.len != 0)
    add_methods(ctx, decl, set_receiver(ctx, set, &members));
  ms_ty_list_free(&members);
  return true;
}

/* `fn Simd[T, N].name()` in intrinsics.ms: names two fresh variables for lane type and lane count. */
static bool add_simd_block(MethodCtx *ctx, const MsDecl *decl) {
  MsCheckProgram *program = ctx->program;
  const MsTypeRef *receiver = decl->u.impl.receiver;
  if (ms_check_is_user_module(program, ctx->module) || receiver->args.len != 2 || !ms_check_name_is(program, receiver->name, "Simd")) return false;
  reset_block(ctx);
  MsTy variables[2];
  for (uint32_t i = 0; i < 2; i++) {
    const MsTypeParam param = {.pos = receiver->args.ptr[i]->pos, .name = receiver->args.ptr[i]->name};
    variables[i] = ms_check_param_variable(program, ctx->module, &param);
    ms_ty_list_push(&ctx->fresh, variables[i]); ms_ty_list_push(&ctx->open, variables[i]);
    ms_name_list_push(&ctx->resolver.names, param.name); ms_ty_list_push(&ctx->resolver.types, variables[i]);
  }
  for (uint32_t w = 0; w < decl->u.impl.bounds.len; w++)
    for (uint32_t i = 0; i < 2; i++)
      if (decl->u.impl.bounds.ptr[w]->name == receiver->args.ptr[i]->name) push_bounds(ctx, variables[i], decl->u.impl.bounds.ptr[w]->bounds);
  const MsName name = ms_check_intern(program, "Simd");
  const MsTy self = ms_ty_intern(&program->types, &(MsTyDesc){.name = name, .id = name, .kind = MS_TY_TYPE, .builtin = MS_BUILTIN_Simd, .args = variables, .arg_count = 2});
  if (ctx->module < program->user_modules) {
    ms_type_ref_record_list_push(&program->type_refs, (MsTypeRefRecord){.module = ctx->module, .node = receiver->id, .ty = self, .offset = receiver->pos.offset, .name = name});
    for (uint32_t i = 0; i < 2; i++) {
      const MsTypeRef *arg = receiver->args.ptr[i];
      ms_type_ref_record_list_push(&program->type_refs, (MsTypeRefRecord){.module = ctx->module, .node = arg->id, .ty = variables[i], .offset = arg->pos.offset, .name = arg->name});
    }
  }
  add_methods(ctx, decl, self);
  return true;
}

static void add_block(MethodCtx *ctx, const MsDecl *decl) {
  MsCheckProgram *program = ctx->program; Resolver *resolver = &ctx->resolver;
  if (add_set_block(ctx, decl) || add_simd_block(ctx, decl)) return;
  bool primitive = false;
  const MsSymbolId id = receiver_symbol(ctx, decl, &primitive);
  if (id == 0) return;
  reset_block(ctx);
  MsTy receiver = MS_TY_NONE; size_t receiver_start = 0, receiver_end = 0;
  if (primitive) {
    receiver = resolver_type(resolver, decl->u.impl.receiver);
  } else {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (sym->def != 0 && ms_defs_get(&program->defs, sym->def)->kind == MS_TY_CONTRACT) {
      ms_check_reportf(program, ctx->module, decl->pos, MS_CHECK_TYPE,
                       "%N is an interface; a method belongs to a type, and a type whose methods match the interface satisfies it", sym->name);
      return;
    }
    if (decl->u.impl.receiver->args.len != sym->var_count) {
      MsStrBuild text = ms_strbuild_new();
      ms_check_appendf(program, &text, "a method of %N names one receiver argument per type parameter, as in 'fn %N", sym->name, sym->name);
      append_parameter_names(ctx, sym, &text); ms_strbuild_append_text(&text, ".name()'");
      ms_check_report(program, ctx->module, decl->pos, MS_CODE(3000, 18), ms_strbuild_finish(&text));
      return;
    }
    enter_form_variables(ctx, sym, decl);
    receiver_start = program->diagnostics.len;
    receiver = resolver_type(resolver, decl->u.impl.receiver);
    receiver_end = program->diagnostics.len;
    for (size_t at = 0; at < ctx->fresh.len; at++)
      if (ms_ty_mentions(&program->types, receiver, ctx->fresh.ptr[at])) ms_ty_list_push(&ctx->open, ctx->fresh.ptr[at]);
  }
  if (receiver == MS_TY_NONE) return;
  add_methods(ctx, decl, receiver);
  const size_t end = program->diagnostics.len;
  if (receiver_end > receiver_start && end > receiver_end) {
    MsCheckDiagList *list = &program->diagnostics;
    const size_t count = receiver_end - receiver_start;
    MsCheckDiag *held = MS_ARENA_NEW_ARRAY(&program->arena, MsCheckDiag, count);
    __builtin_memcpy(held, list->ptr + receiver_start, count * sizeof *held);
    __builtin_memmove(list->ptr + receiver_start, list->ptr + receiver_end, (end - receiver_end) * sizeof *held);
    __builtin_memcpy(list->ptr + (end - count), held, count * sizeof *held);
  }
}

static int64_t compare_keys(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsMethodKey *a = (const MsMethodKey *)(const void *)left, *b = (const MsMethodKey *)(const void *)right;
  return a->key != b->key ? (a->key < b->key ? -1 : 1) : (a->entry < b->entry ? -1 : a->entry > b->entry);
}

uint32_t ms_check_method_head(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  if (row->kind == MS_TY_VARIABLE) return MS_METHOD_HEAD_ANY;
  const bool nominal = row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE || row->kind == MS_TY_NATIVE;
  return nominal && row->def != 0 ? row->def << 1 : 1u | (uint32_t)row->kind << 8 | (uint32_t)row->builtin << 16;
}

void ms_check_head_methods(const MsCheckProgram *program, MsName name, uint32_t head, bool any_head, MsMethodFn visit, void *ctx) {
  const MsMethodKeyList *list = &program->method_index.by_head;
  const uint64_t own = (uint64_t)name << 32 | head, any = (uint64_t)name << 32 | MS_METHOD_HEAD_ANY;
  size_t at = head != MS_METHOD_HEAD_ANY ? ms_method_key_lower_bound(list, own) : list->len;
  size_t open = any_head ? ms_method_key_lower_bound(list, any) : list->len;
  for (;;) {
    const bool take_own = at < list->len && list->ptr[at].key == own, take_any = open < list->len && list->ptr[open].key == any;
    if (!take_own && !take_any) return;
    const bool first = take_own && (!take_any || list->ptr[at].entry < list->ptr[open].entry);
    const MsMethodEntry *entry = &program->methods.ptr[list->ptr[first ? at++ : open++].entry];
    if (entry->source != NULL) visit(ctx, entry);
  }
}

typedef enum IndexKey { KEY_NAME, KEY_HEAD } IndexKey;

static void extend_index(MsMethodKeyList *list, const MsCheckProgram *program, size_t from, IndexKey by) {
  MsMethodKeyList added = {0}, merged = {0};
  for (size_t i = from; i < program->methods.len; i++) {
    const MsMethodEntry *e = &program->methods.ptr[i];
    const uint64_t key = by == KEY_NAME ? e->name : (uint64_t)e->name << 32 | ms_check_method_head(program, e->receiver);
    ms_method_key_list_push(&added, (MsMethodKey){.key = key, .entry = (uint32_t)i});
  }
  if (added.len > 1) ms_sort((uint8_t *)added.ptr, added.len, sizeof *added.ptr, compare_keys, NULL);
  ms_method_key_list_reserve(&merged, list->len + added.len);
  size_t l = 0, r = 0;
  while (l < list->len || r < added.len) {
    const bool take_l = r == added.len || (l < list->len && compare_keys(NULL, (const uint8_t *)&list->ptr[l], (const uint8_t *)&added.ptr[r]) <= 0);
    ms_method_key_list_push(&merged, take_l ? list->ptr[l++] : added.ptr[r++]);
  }
  ms_method_key_list_free(list); ms_method_key_list_free(&added);
  *list = merged;
}

static void index_decls(MsCheckProgram *program, size_t from) {
  MsMethodIndex *idx = &program->method_index;
  if (idx->decl_modules < program->modules.len) {
    idx->by_decl = ms_realloc(idx->by_decl, program->modules.len * sizeof *idx->by_decl);
    for (size_t m = idx->decl_modules; m < program->modules.len; m++) idx->by_decl[m] = NULL;
    idx->decl_modules = program->modules.len;
  }
  for (size_t i = from; i < program->methods.len; i++) {
    const MsMethodEntry *e = &program->methods.ptr[i];
    uint32_t *row = idx->by_decl[e->module];
    const uint32_t had = row == NULL ? 0 : row[0];
    if (row == NULL || e->source->id >= had) {
      const uint32_t nodes = program->modules.ptr[e->module].tree->node_count;
      const uint32_t size = nodes > e->source->id ? nodes : e->source->id + 1;
      row = ms_realloc(row, ((size_t)size + 1) * sizeof *row);
      __builtin_memset(row + 1 + had, 0, (size_t)(size - had) * sizeof *row);
      row[0] = size; idx->by_decl[e->module] = row;
    }
    uint32_t *slot = &idx->by_decl[e->module][e->source->id + 1];
    if (*slot == 0) *slot = (uint32_t)i + 1;
  }
}

const MsMethodEntry *ms_check_method_at(const MsCheckProgram *program, uint32_t module, uint32_t node) {
  const MsMethodIndex *idx = &program->method_index;
  if (module >= idx->decl_modules || idx->by_decl[module] == NULL || node >= idx->by_decl[module][0]) return NULL;
  const uint32_t at = idx->by_decl[module][node + 1];
  return at != 0 ? &program->methods.ptr[at - 1] : NULL;
}

static void add_interface_defaults(MethodCtx *ctx, const MsDecl *decl) {
  MsCheckProgram *program = ctx->program;
  const MsSymbolId sym_id = ms_check_decl_symbol(program, ctx->module, decl->id);
  if (sym_id == 0 || program->symbols.ptr[sym_id].def == 0) return;
  const MsSymbol *sym = &program->symbols.ptr[sym_id];
  const MsDef *def = ms_defs_get(&program->defs, sym->def);
  for (uint32_t i = 0; i < decl->u.iface.methods.len && i < def->operations.len; i++) {
    const MsMethod *m = decl->u.iface.methods.ptr[i];
    if (!ms_func_has_body(&m->func)) continue;
    const MsOperation *op = &def->operations.ptr[i];
    const MsTypeParam self_param = {.pos = m->pos, .name = ms_check_intern(program, "Self")};
    const MsTy self_var = ms_check_param_variable(program, ctx->module, &self_param);
    ms_ty_list_push(&ms_ty_variable(&program->types, self_var)->bounds, sym->ty);
    MsTyList vars = {0};
    ms_ty_list_push(&vars, self_var);
    for (size_t v = 0; v < def->variables.len; v++) ms_ty_list_push(&vars, def->variables.ptr[v]);
    for (size_t v = 0; v < op->variables.len; v++) ms_ty_list_push(&vars, op->variables.ptr[v]);
    ms_method_list_push(&program->methods, (MsMethodEntry){
        .name = m->func.name, .receiver = self_var, .ty = ms_ty_replace(&program->types, op->ty, sym->ty, self_var),
        .variables = vars, .shared = (uint32_t)(1 + def->variables.len), .module = ctx->module, .source = m, .default_iface = sym_id});
  }
}

void ms_check_methods(MsCheckProgram *program, uint32_t module) {
  MethodCtx ctx = {.program = program, .module = module, .pending = {.first = program->methods.len}};
  resolver_init(&ctx.resolver, program, module);
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (tree->decls[i]->kind == MS_D_IMPL) add_block(&ctx, tree->decls[i]);
    else if (tree->decls[i]->kind == MS_D_INTERFACE) add_interface_defaults(&ctx, tree->decls[i]);
  }
  ms_ty_list_free(&ctx.fresh); ms_ty_list_free(&ctx.open); resolver_free(&ctx.resolver);
  ms_name_heads_free(&ctx.pending.heads); ms_free(ctx.pending.next);
  MsMethodIndex *idx = &program->method_index;
  if (idx->indexed != program->methods.len) {
    extend_index(&idx->by_name, program, idx->indexed, KEY_NAME);
    index_decls(program, idx->indexed);
    extend_index(&idx->by_head, program, idx->indexed, KEY_HEAD);
    idx->indexed = program->methods.len;
  }
}

/* ---- lookup ---- */

static bool unify(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound, bool tolerant, bool through) {
  if (tolerant && (ms_ty_is_invalid(types, actual) || ms_ty_is_invalid(types, pattern))) return true;
  for (size_t i = 0; i < count; i++) {
    if (vars[i] != pattern) continue;
    if (bound[i] != MS_TY_NONE) {
      if (bound[i] == actual || (tolerant && ms_ty_is_invalid(types, bound[i]))) return true;
      if (tolerant) return false;
      const MsTy inner = ms_ty_unwrap_nullable(types, bound[i]);
      if (inner != MS_TY_NONE && inner == actual) return true;
      if (ms_ty_unwrap_nullable(types, actual) == bound[i]) { bound[i] = actual; return true; }
      return false;
    }
    bound[i] = actual;
    return true;
  }
  if (!ms_ty_has_variable(types, pattern)) return pattern == actual;
  const MsTy held = ms_ty_unref(types, pattern);
  if (through && held != pattern && ms_ty_unref(types, actual) == actual && ms_ty_ref_is_itself(types, actual))
    return unify(types, held, actual, vars, count, bound, tolerant, through);
  const MsTyRow *want = ms_ty_row(types, pattern), *have = ms_ty_row(types, actual);
  if (want->id != have->id || want->kind != have->kind || want->arg_count != have->arg_count ||
      want->param_count != have->param_count || (!tolerant && want->result_ref != have->result_ref)) return false;
  for (uint32_t i = 0; i < want->arg_count; i++)
    if (!unify(types, ms_ty_args(types, pattern)[i], ms_ty_args(types, actual)[i], vars, count, bound, tolerant, through)) return false;
  for (uint32_t i = 0; i < want->param_count; i++) {
    const MsTyParam *l = &ms_ty_params(types, pattern)[i], *r = &ms_ty_params(types, actual)[i];
    const uint8_t wm = ms_ty_param_flags(types, l->flags, r->ty), hm = ms_ty_param_flags(types, r->flags, r->ty);
    if ((!tolerant && (wm & ~MS_PARAM_LIFTED) != (hm & ~MS_PARAM_LIFTED)) || !unify(types, l->ty, r->ty, vars, count, bound, tolerant, through)) return false;
  }
  return want->kind != MS_TY_FUNCTION || ((want->result == MS_TY_NONE || have->result == MS_TY_NONE) ? tolerant : unify(types, want->result, have->result, vars, count, bound, tolerant, through));
}

bool ms_check_unify_ext(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound, bool tolerant) {
  return unify(types, pattern, actual, vars, count, bound, tolerant, true);
}
bool ms_check_unify_receiver(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound) {
  return unify(types, pattern, actual, vars, count, bound, false, false);
}

bool ms_check_bounds_satisfied(MsCheckProgram *program, const MsTy *vars, size_t count, const MsTy *bound) {
  for (size_t i = 0; i < count; i++) {
    if (bound[i] == MS_TY_NONE) return false;
    const MsTyVariable *rec = ms_ty_variable(&program->types, vars[i]);
    for (size_t at = 0; at < rec->bounds.len; at++)
      if (!ms_check_implements(program, bound[i], ms_ty_subst(&program->types, rec->bounds.ptr[at], vars, bound, count))) return false;
  }
  return true;
}

static void find_in_contract(MsCheckProgram *program, MsTy contract, MsName name, MsTy implementor, MsMethodMatchList *out) {
  const MsOperation *op = ms_check_find_operation(program, contract, name);
  if (op == NULL) return;
  for (size_t i = 0; i < out->len; i++) if (out->ptr[i].operation == op && out->ptr[i].contract == contract) return;
  ms_method_match_list_push(out, (MsMethodMatch){.ty = ms_check_operation_type(program, contract, op, implementor), .contract = contract, .operation = op});
}

bool ms_check_infer_default_args(MsCheckProgram *program, const MsMethodEntry *entry, MsTy receiver, MsTy *bound) {
  if (entry->default_iface == 0 || entry->shared <= 1) return true;
  const MsSymbol *sym = &program->symbols.ptr[entry->default_iface];
  const MsDef *def = sym->def != 0 ? ms_defs_get(&program->defs, sym->def) : NULL;
  if (def == NULL) return false;
  for (size_t i = 0; i < def->operations.len; i++) {
    const MsOperation *op = &def->operations.ptr[i];
    MsMethodMatchList own = {0};
    ms_check_find_source_method(program, receiver, op->name, &own);
    if (own.len == 1) (void)ms_check_unify_ext(&program->types, ms_ty_replace(&program->types, op->ty, sym->ty, receiver), own.ptr[0].ty, entry->variables.ptr + 1, entry->shared - 1, bound + 1, true);
    ms_method_match_list_free(&own);
  }
  for (size_t i = 1; i < entry->shared; i++) if (bound[i] == MS_TY_NONE) return false;
  return true;
}

static void find_methods_by_name(MsCheckProgram *program, MsTy receiver, MsName name, bool defaults, MsMethodMatchList *out) {
  const MsMethodKeyList *named = &program->method_index.by_name;
  const MsName recv_id = ms_ty_row(&program->types, receiver)->id;
  for (size_t slot = ms_method_key_lower_bound(named, name); slot < named->len && named->ptr[slot].key == name; slot++) {
    const MsMethodEntry *e = &program->methods.ptr[named->ptr[slot].entry];
    if ((e->default_iface != 0) != defaults) continue;
    if (!defaults) {
      const MsTyRow *erow = ms_ty_row(&program->types, e->receiver);
      if (erow->kind != MS_TY_VARIABLE && erow->id != recv_id) continue;
    }
    MsTy stack_bound[MAX_METHOD_VARIABLES], *bound = e->shared > MAX_METHOD_VARIABLES ? ms_alloc_zeroed(e->shared * sizeof *bound) : stack_bound;
    for (uint32_t at = 0; bound == stack_bound && at < e->shared; at++) bound[at] = MS_TY_NONE;
    if (ms_check_unify_receiver(&program->types, e->receiver, receiver, e->variables.ptr, e->shared, bound) &&
        (!defaults || ms_check_infer_default_args(program, e, receiver, bound)) &&
        ms_check_bounds_satisfied(program, e->variables.ptr, e->shared, bound))
      ms_method_match_list_push(out, (MsMethodMatch){.ty = ms_ty_subst(&program->types, e->ty, e->variables.ptr, bound, e->shared), .entry = e});
    if (bound != stack_bound) ms_free(bound);
  }
}

void ms_check_find_source_method(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out) { find_methods_by_name(program, receiver, name, false, out); }

void ms_check_find_method(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out) {
  const MsTyKind kind = ms_ty_kind(&program->types, receiver);
  if (kind == MS_TY_CONTRACT) find_in_contract(program, receiver, name, receiver, out);
  else if (kind == MS_TY_VARIABLE) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, receiver);
    for (size_t i = 0; i < rec->bounds.len; i++)
      if (ms_ty_kind(&program->types, rec->bounds.ptr[i]) == MS_TY_CONTRACT) find_in_contract(program, rec->bounds.ptr[i], name, receiver, out);
  } else ms_check_find_source_method(program, receiver, name, out);
  ms_check_find_native(program, receiver, name, out);
  if (out->len == 0 && kind != MS_TY_CONTRACT && kind != MS_TY_VARIABLE) find_methods_by_name(program, receiver, name, true, out);
}

/* ---- reachable method targets ---- */

static const MsDef *target_contract_def(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  return row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

typedef struct TargetVisit { MsTargetFn visit; void *ctx; } TargetVisit;
static void visit_target(void *ctx, const MsMethodEntry *entry) { const TargetVisit *t = ctx; t->visit(t->ctx, entry->module, entry->source->id); }

void ms_check_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx) {
  if (ty != MS_TY_NONE && ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE)
    ms_check_head_methods(program, name, ms_check_method_head(program, ty), true, visit_target, &(TargetVisit){visit, ctx});
}

MS_LIST_DEFINE(TargetDefList, target_def_list, uint32_t)
typedef struct TargetCount { MsTargetFn visit; void *ctx; bool found; } TargetCount;
static void visit_counted(void *ctx, uint32_t module, uint32_t node) {
  TargetCount *c = ctx;
  c->found = true;
  c->visit(c->ctx, module, node);
}

static bool structural_method_walk(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx,
                                   TargetDefList *seen_defs, bool track_vars) {
  if (ty == MS_TY_NONE || name == MS_NAME_EMPTY) return false;
  const MsTyTable *types = &program->types;
  const MsTy raw = ms_ty_unref(types, ty);
  const MsTyRow *row = ms_ty_row(types, raw);
  if (row->kind == MS_TY_VARIABLE) return track_vars;
  if (row->kind == MS_TY_PRIMITIVE || row->kind == MS_TY_INVALID || row->kind == MS_TY_FUNCTION) return false;
  if (row->builtin == (uint8_t)MS_BUILTIN_Ptr || row->builtin == (uint8_t)MS_BUILTIN_ConstPtr || row->builtin == (uint8_t)MS_BUILTIN_CFn) return false;
  TargetCount counted = {.visit = visit, .ctx = ctx, .found = false};
  ms_check_method_targets(program, raw, name, visit_counted, &counted);
  /* User records/enums with an explicit implementation override structural traversal; built-in containers
   * (List, Map, Set, Nullable, Result, etc.) always delegate to their type arguments. */
  if (counted.found && row->builtin == 0) return false;
  bool reached_var = false;
  for (size_t i = 0; i < row->arg_count; i++) {
    reached_var |= structural_method_walk(program, types->args_pool.ptr[row->args_at + i], name, visit, ctx, seen_defs, track_vars);
  }
  if (!counted.found && (row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE) && row->def != 0) {
    for (size_t i = 0; i < seen_defs->len; i++) if (seen_defs->ptr[i] == row->def) return reached_var;
    target_def_list_push(seen_defs, row->def);
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    if (def == NULL) return reached_var;
    /* Any MS_TY_VARIABLE in def->fields/cases is def's own type parameter, already visited via row->args above. */
    for (size_t i = 0; i < def->fields.len; i++) structural_method_walk(program, def->fields.ptr[i].ty, name, visit, ctx, seen_defs, false);
    for (size_t c = 0; c < def->cases.len; c++) {
      for (size_t f = 0; f < def->cases.ptr[c].fields.len; f++)
        structural_method_walk(program, def->cases.ptr[c].fields.ptr[f].ty, name, visit, ctx, seen_defs, false);
    }
  }
  return reached_var;
}

bool ms_check_structural_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx) {
  TargetDefList seen = {0};
  const bool reached_var = structural_method_walk(program, ty, name, visit, ctx, &seen, true);
  target_def_list_free(&seen);
  return reached_var;
}

static bool is_structural_op(const MsCheckProgram *program, MsName name) {
  const MsSpan text = ms_names_span(program->names, name);
  return ms_span_is_text(text, "equals") || ms_span_is_text(text, "hash") || ms_span_is_text(text, "clone") ||
         ms_span_is_text(text, "to_string") || ms_span_is_text(text, "to_json");
}

static void target_implementors(const MsCheckProgram *program, MsTy contract_ty, MsTy concrete, MsTargetFn visit, void *ctx) {
  const MsDef *contract = target_contract_def(program, contract_ty);
  if (contract == NULL) return;
  for (size_t i = 0; i < contract->operations.len; i++) {
    const MsName op_name = contract->operations.ptr[i].name;
    if (is_structural_op(program, op_name)) ms_check_structural_method_targets(program, concrete, op_name, visit, ctx);
    else ms_check_method_targets(program, concrete, op_name, visit, ctx);
  }
  /* `Hashable` implies `Equal`: hash tables compare keys via `equals` after hashing. */
  if (ms_ty_is(&program->types, contract_ty, MS_BUILTIN_Hashable)) {
    MsName equals = MS_NAME_EMPTY;
    if (ms_names_find(program->names, ms_span_of_text("equals"), &equals)) {
      ms_check_structural_method_targets(program, concrete, equals, visit, ctx);
    }
  }
}

static void cleanup_targets_walk(const MsCheckProgram *program, MsTy ty, MsName close, MsName drop, MsTargetFn visit, void *ctx) {
  if (ty == MS_TY_NONE) return;
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  if (row->kind == MS_TY_PRIMITIVE || row->kind == MS_TY_INVALID || row->kind == MS_TY_VARIABLE || row->kind == MS_TY_FUNCTION) return;
  if (row->builtin == (uint8_t)MS_BUILTIN_Ref || row->builtin == (uint8_t)MS_BUILTIN_Ptr ||
      row->builtin == (uint8_t)MS_BUILTIN_ConstPtr || row->builtin == (uint8_t)MS_BUILTIN_CFn) return;
  if (close != MS_NAME_EMPTY) ms_check_method_targets(program, ty, close, visit, ctx);
  if (drop != MS_NAME_EMPTY) ms_check_method_targets(program, ty, drop, visit, ctx);
  if ((row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE) && row->def != 0) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    if (def != NULL && def->symbol < program->symbols.len) {
      const MsSymbol *sym = &program->symbols.ptr[def->symbol];
      if (sym->decl != NULL) visit(ctx, sym->module, sym->decl->id);
    }
  }
  for (size_t i = 0; i < row->arg_count; i++) cleanup_targets_walk(program, types->args_pool.ptr[row->args_at + i], close, drop, visit, ctx);
}

void ms_check_cleanup_targets(const MsCheckProgram *program, MsTy ty, MsTargetFn visit, void *ctx) {
  MsName close = MS_NAME_EMPTY, drop = MS_NAME_EMPTY;
  (void)ms_names_find(program->names, ms_span_of_text("close"), &close);
  (void)ms_names_find(program->names, ms_span_of_text("drop"), &drop);
  if (close == MS_NAME_EMPTY && drop == MS_NAME_EMPTY) return;
  cleanup_targets_walk(program, ty, close, drop, visit, ctx);
}

typedef struct IterVisit { const MsCheckProgram *program; MsName next; MsTargetFn visit; void *ctx; MsTargetFn cleanup_visit; void *cleanup_ctx; } IterVisit;
static void visit_iter_target(void *ctx, const MsMethodEntry *entry) {
  const IterVisit *t = ctx;
  t->visit(t->ctx, entry->module, entry->source->id);
  const MsTy cur = ms_ty_unref(&t->program->types, ms_ty_result(&t->program->types, entry->ty));
  if (t->next != MS_NAME_EMPTY) ms_check_method_targets(t->program, cur, t->next, t->visit, t->ctx);
  ms_check_cleanup_targets(t->program, cur, t->cleanup_visit, t->cleanup_ctx);
}

void ms_check_iter_targets(const MsCheckProgram *program, MsTy ty, MsTargetFn visit, void *ctx, MsTargetFn cleanup_visit, void *cleanup_ctx) {
  MsName iterate = MS_NAME_EMPTY, next = MS_NAME_EMPTY;
  if (ty == MS_TY_NONE || ms_ty_kind(&program->types, ty) == MS_TY_VARIABLE || !ms_names_find(program->names, ms_span_of_text("iterate"), &iterate)) return;
  (void)ms_names_find(program->names, ms_span_of_text("next"), &next);
  ms_check_head_methods(program, iterate, ms_check_method_head(program, ty), true, visit_iter_target, &(IterVisit){program, next, visit, ctx, cleanup_visit, cleanup_ctx});
}

void ms_check_view_targets(const MsCheckProgram *program, const MsConversion *conversion, MsTargetFn visit, void *ctx) {
  target_implementors(program, conversion->to, conversion->from, visit, ctx);
  /* Every interface vtable exposes a `to_string` slot backed by the concrete value's structural text hook. */
  MsName to_string = MS_NAME_EMPTY;
  if (ms_names_find(program->names, ms_span_of_text("to_string"), &to_string)) {
    ms_check_structural_method_targets(program, conversion->from, to_string, visit, ctx);
  }
  ms_check_cleanup_targets(program, conversion->from, visit, ctx);
}

static void visit_bound_implementors(const MsCheckProgram *program, const MsTy *type_args, size_t arg_count, const MsTy *vars, size_t var_count, MsTargetFn visit, void *ctx) {
  for (size_t i = 0; i < arg_count && i < var_count; i++) {
    const MsTyRow *row = ms_ty_row(&program->types, vars[i]); const MsTy concrete = type_args[i];
    if (row->kind != MS_TY_VARIABLE || concrete == MS_TY_NONE) continue;
    const MsTyList *bounds = &program->types.variables.ptr[row->def].bounds;
    for (size_t b = 0; b < bounds->len; b++) target_implementors(program, bounds->ptr[b], concrete, visit, ctx);
  }
}

void ms_check_instantiation_targets(const MsCheckProgram *program, const MsCall *call, MsTargetFn visit, void *ctx) {
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) return;
  for (uint32_t i = 0; i < call->type_arg_count; i++) ms_check_cleanup_targets(program, call->type_args[i], visit, ctx);
  if (call->callee.kind == MS_REF_FUNCTION) {
    if (call->type_arg_count == 0) return;
    if (call->callee.decl.module < program->modules.len) {
      const MsModuleInfo *info = &program->modules.ptr[call->callee.decl.module];
      for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
        const MsSymbol *sym = &program->symbols.ptr[id];
        if (sym->decl != NULL && sym->decl->id == call->callee.decl.node) {
          visit_bound_implementors(program, call->type_args, call->type_arg_count, program->symbol_vars.ptr + sym->var_at, sym->var_count, visit, ctx);
          break;
        }
      }
    }
    return;
  }
  const MsMethodEntry *method = ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node);
  if (method == NULL) return;
  if (method->shared > 0 && call->callee.owner != MS_TY_NONE) {
    MsTy bound[MAX_METHOD_VARIABLES] = {0};
    const size_t nshared = method->shared < MAX_METHOD_VARIABLES ? method->shared : MAX_METHOD_VARIABLES;
    const MsTy raw_owner = ms_ty_unref(&program->types, call->callee.owner);
    if (ms_check_unify_receiver(&program->types, method->receiver, raw_owner, method->variables.ptr, nshared, bound)) {
      visit_bound_implementors(program, bound, nshared, method->variables.ptr, nshared, visit, ctx);
    }
  }
  if (call->type_arg_count > 0 && method->variables.len > method->shared) {
    visit_bound_implementors(program, call->type_args, call->type_arg_count,
                             method->variables.ptr + method->shared, method->variables.len - method->shared, visit, ctx);
  }
}
