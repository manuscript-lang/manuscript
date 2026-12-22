/* Owns inspect.h. */
#include "tooling/inspect.h"

#include "base/message.h"
#include "base/sort.h"
#include "tooling/effects_reach.h"
#include "compiler/check/program.h"

typedef struct Collect {
  MsArena *arena;
  const MsCheckProgram *program;
  MsInspection *out;
  const MsReach *reach;
  uint32_t module;
  MsSpan file;
} Collect;

static MsSpan keep(Collect *c, MsStrBuild *text) {
  const MsSpan span = ms_arena_copy(c->arena, ms_strbuild_span(text));
  ms_strbuild_free(text);
  return span;
}

static MsSpan name_text(const Collect *c, MsName name) {
  return ms_names_span(c->program->names, name);
}

static MsSpan show_type(Collect *c, MsTy ty) {
  MsStrBuild text = ms_strbuild_new();
  ms_ty_show(&text, c->program->names, &c->program->types, ty);
  return keep(c, &text);
}

static MsSpan join_id(Collect *c, MsSpan file, const char *kind, MsSpan name) {
  return ms_message_format(c->arena, "%S#%s#%S", file, kind, name);
}

/* ---- declarations ---- */

static MsSpan decl_name(Collect *c, const MsDecl *decl);
static const char *entity_kind(const MsDecl *decl);

static const char *entity_kind(const MsDecl *decl) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: return "fn";
  case MS_D_CONST: return "constant";
  case MS_D_TYPE: return "type";
  case MS_D_ENUM: return "alternative";
  case MS_D_ALIAS: return "alias";
  case MS_D_INTERFACE: return "interface";
  case MS_D_IMPL: return "impl";
  case MS_D_TEST: return decl->u.test.verify ? "verify" : decl->u.test.bench ? "bench" : "test";
  }
  return "fn";
}

/* The name a declaration binds, or the empty span (an impl, a test). */
static MsSpan bound_name(const Collect *c, const MsDecl *decl) {
  MsName name = 0;
  return ms_decl_name(decl, &name) ? name_text(c, name) : (MsSpan){0};
}

/* The text of a written type: `Shape`, `List[Int]`. */
static MsSpan type_ref_name(const Collect *c, const MsTypeRef *ref) {
  return ref != NULL && ref->kind == MS_TYPE_NAMED ? name_text(c, ref->name) : (MsSpan){0};
}

static MsSpan decl_name(Collect *c, const MsDecl *decl) {
  if (decl->kind == MS_D_TEST) {
    return decl->u.test.name;
  }
  if (decl->kind == MS_D_IMPL) {
    return type_ref_name(c, decl->u.impl.receiver);
  }
  return bound_name(c, decl);
}

static MsSpan decl_id(Collect *c, MsSpan file, const MsDecl *decl) {
  if (decl->kind == MS_D_IMPL) {
    return ms_message_format(c->arena, "%S#impl#%z", file, (size_t)decl->pos.offset);
  }
  return join_id(c, file, entity_kind(decl), decl->kind == MS_D_TEST ? decl->u.test.name : bound_name(c, decl));
}

static MsSpan method_id(Collect *c, const MsMethodEntry *entry) {
  const MsSpan file = ms_names_span(c->program->names, c->program->modules.ptr[entry->module].file);
  return ms_message_format(c->arena, "%S#method#%z", file, (size_t)entry->source->pos.offset);
}

static bool has_body(const MsMethodEntry *entry) {
  return entry->source != NULL && ms_func_has_body(&entry->source->func);
}

/* ---- entities ---- */

static void add_entity(Collect *c, MsSpan id, MsSpan checker_id, const char *kind, MsSpan name, MsSpan ty, MsPos pos,
                       bool exported, MsPurity purity, const MsEffectNames *effects, const MsEffectNames *permits) {
  MsEntity entity = {.id = id, .checker_id = checker_id, .kind = ms_span_of_text(kind), .name = name, .ty = ty,
                     .file = c->file, .pos = pos, .exported = exported, .purity = purity};
  for (uint32_t i = 0; effects != NULL && i < effects->count; i++) {
    ms_span_list_push(&entity.effects, effects->names[i]);
  }
  for (uint32_t i = 0; permits != NULL && i < permits->count; i++) {
    ms_span_list_push(&entity.permits, permits->names[i]);
  }
  ms_entity_list_push(&c->out->entities, entity);
}

/* The symbol the module binds `decl` to, or NULL. */
static const MsSymbol *symbol_of(const Collect *c, const MsDecl *decl) {
  MsName name = 0;
  if (!ms_decl_name(decl, &name)) {
    return NULL;
  }
  const MsSymbolId *found = ms_scope_get(&c->program->modules.ptr[c->module].scope, name);
  const MsSymbol *symbol = found == NULL ? NULL : &c->program->symbols.ptr[*found];
  return symbol != NULL && symbol->decl == decl ? symbol : NULL;
}

static void collect_decl(Collect *c, const MsDecl *decl) {
  const MsSymbol *symbol = symbol_of(c, decl);
  MsSpan ty = {0};
  MsPurity purity = MS_PURITY_PURE;
  const MsEffectNames *effects = NULL;
  const MsEffectNames *permits = NULL;
  if (decl->kind == MS_D_FN || decl->kind == MS_D_CONST) {
    const uint32_t index = ms_reach_find(c->reach, c->module, decl->id);
    if (index != UINT32_MAX) {
      effects = &c->reach->declared[index];
      permits = &c->reach->permits[index];
      purity = c->reach->purity[index];
    }
  }
  if (symbol != NULL && decl->kind == MS_D_FN && symbol->ty != MS_TY_NONE) {
    ty = show_type(c, symbol->ty);
  }
  const MsSpan id = decl_id(c, c->file, decl);
  const MsSpan checker_id = symbol != NULL ? name_text(c, symbol->id) : (MsSpan){0};
  add_entity(c, id, checker_id, entity_kind(decl), decl_name(c, decl), ty, decl->pos, decl->is_exported, purity,
             effects, permits);
}

static void collect_methods(Collect *c) {
  for (size_t i = 0; i < c->program->methods.len; i++) {
    const MsMethodEntry *entry = &c->program->methods.ptr[i];
    if (entry->module != c->module || !has_body(entry)) {
      continue;
    }
    MsStrBuild receiver = ms_strbuild_new();
    ms_ty_show(&receiver, c->program->names, &c->program->types, entry->receiver);
    const MsSpan id = method_id(c, entry);
    const MsSpan name = ms_message_format(c->arena, "%S.%S", ms_strbuild_span(&receiver), name_text(c, entry->source->func.name));
    ms_strbuild_free(&receiver);
    MsPurity purity = MS_PURITY_PURE;
    const MsEffectNames *effects = NULL;
    const MsEffectNames *permits = NULL;
    const uint32_t index = ms_reach_find(c->reach, c->module, entry->source->id);
    if (index != UINT32_MAX) {
      effects = &c->reach->declared[index];
      permits = &c->reach->permits[index];
      purity = c->reach->purity[index];
    }
    add_entity(c, id, ms_message_format(c->arena, "method%z", i), "method", name, show_type(c, entry->ty),
               entry->source->pos, false, purity, effects, permits);
  }
}

static int64_t compare_entity(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  return ms_span_compare(((const MsEntity *)(const void *)left)->id, ((const MsEntity *)(const void *)right)->id);
}

void ms_inspect_collect(MsArena *arena, const MsCheckProgram *program, bool std, MsInspection *out) {
  const MsReach reach = ms_check_effects(program, arena);
  Collect c = {.arena = arena, .program = program, .out = out, .reach = &reach};
  for (uint32_t m = 0; m < (std ? (uint32_t)program->modules.len : program->user_modules); m++) {
    c.module = m;
    c.file = ms_names_span(program->names, program->modules.ptr[m].file);
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t d = 0; d < tree->ndecls; d++) {
      collect_decl(&c, tree->decls[d]);
    }
    collect_methods(&c);
  }
  ms_sort((uint8_t *)out->entities.ptr, out->entities.len, sizeof(MsEntity), compare_entity, NULL);
}

void ms_inspection_free(MsInspection *inspection) {
  for (size_t i = 0; i < inspection->entities.len; i++) {
    ms_span_list_free(&inspection->entities.ptr[i].effects);
    ms_span_list_free(&inspection->entities.ptr[i].permits);
  }
  ms_entity_list_free(&inspection->entities);
}
