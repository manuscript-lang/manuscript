/* compiler/mir/mir_boxing.c: boxing of recursive alternatives and optionals. Owns the memo tables of a
 * MirBoxing; the module it reads belongs to the caller. */
#include "compiler/mir/mir_layout.h"

#include "base/alloc.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "compiler/mir/mir_print.h"

typedef struct BoxKey {
  uint32_t id;
  MsSpan name;
} BoxKey;

static int64_t cmp_box_key(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  BoxKey left, right;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  const size_t min = left.name.len < right.name.len ? left.name.len : right.name.len;
  for (size_t i = 0; i < min; i++) {
    if (left.name.ptr[i] != right.name.ptr[i]) {
      return left.name.ptr[i] < right.name.ptr[i] ? -1 : 1;
    }
  }
  if (left.name.len != right.name.len) {
    return left.name.len < right.name.len ? -1 : 1;
  }
  return left.id < right.id ? -1 : (left.id > right.id ? 1 : 0);
}

/* Pre-populates recursive boxing decisions in canonical alphabetical order of type names so mutually
 * recursive cycles (e.g. Ping <-> Pong?) always break at the exact same edge across every CGU, pass,
 * and `mir_ty_opt_boxed` query, independent of function emission order or unrelated files. */
static void precompute_boxing(MirBoxing *boxing) {
  const MirModule *module = boxing->module;
  const size_t nalts = module->alts.len;
  if (nalts > 0) {
    BoxKey *keys = ms_alloc(nalts * sizeof *keys);
    for (size_t i = 0; i < nalts; i++) {
      keys[i] = (BoxKey){.id = (uint32_t)i, .name = ms_names_span(&module->names, module->alts.ptr[i].name)};
    }
    if (nalts > 1) {
      ms_sort((uint8_t *)keys, nalts, sizeof *keys, cmp_box_key, NULL);
    }
    for (size_t i = 0; i < nalts; i++) {
      (void)mir_boxing_alt(boxing, keys[i].id);
    }
    ms_free(keys);
  }

  const size_t ntypes = module->types.kinds.len;
  size_t nopts = 0;
  for (size_t i = 0; i < ntypes; i++) {
    if (module->types.kinds.ptr[i]->kind == MK_OPT) {
      nopts++;
    }
  }
  if (nopts > 0) {
    MsArena tmp = ms_arena_new();
    MsStrBuild scratch = ms_strbuild_new();
    BoxKey *keys = ms_alloc(nopts * sizeof *keys);
    size_t at = 0;
    for (size_t i = 0; i < ntypes; i++) {
      const MirTyData *td = module->types.kinds.ptr[i];
      if (td->kind != MK_OPT) continue;
      ms_strbuild_clear(&scratch);
      mir_print_ty(module, td->elem, &scratch);
      keys[at++] = (BoxKey){.id = td->elem, .name = ms_arena_copy(&tmp, ms_strbuild_span(&scratch))};
    }
    if (at > 1) {
      ms_sort((uint8_t *)keys, at, sizeof *keys, cmp_box_key, NULL);
    }
    for (size_t i = 0; i < at; i++) {
      (void)mir_boxing_opt(boxing, keys[i].id);
    }
    ms_free(keys);
    ms_strbuild_free(&scratch);
    ms_arena_free(&tmp);
  }
}

void mir_boxing_init(MirBoxing *boxing, const MirModule *module) {
  *boxing = (MirBoxing){.module = module, .arena = ms_arena_new()};
  boxing->alts = MS_ARENA_NEW_ARRAY(&boxing->arena, uint8_t, module->alts.len + 1);
  boxing->opts = MS_ARENA_NEW_ARRAY(&boxing->arena, uint8_t, module->types.kinds.len + 1);
  precompute_boxing(boxing);
}

void mir_boxing_free(MirBoxing *boxing) {
  ms_arena_free(&boxing->arena);
  *boxing = (MirBoxing){0};
}

static bool seen_has(const MirTyList *seen, MirTy type) {
  for (size_t index = 0; index < seen->len; index++) {
    if (seen->ptr[index] == type) {
      return true;
    }
  }
  return false;
}

static bool reaches_by_value(MirBoxing *boxing, MirTy from, MirTy target, MirTyList *seen);

/* One field type of the type being searched: true when it is the target or leads to it by value. */
static bool reaches_through(MirBoxing *boxing, MirTy child, MirTy target, MirTyList *seen) {
  if (child == target) {
    return true;
  }
  if (seen_has(seen, child)) {
    return false;
  }
  mir_tylist_push(seen, child);
  const MirTyData *data = mir_ty_data(boxing->module, child);
  /* Another boxed alternative or optional is one pointer: the search stops there. */
  if (data->kind == MK_ALT && mir_boxing_alt(boxing, data->id)) {
    return false;
  }
  if (data->kind == MK_OPT && mir_boxing_opt(boxing, data->elem)) {
    return false;
  }
  return reaches_by_value(boxing, child, target, seen);
}

static bool reaches_in_fields(MirBoxing *boxing, const MirField *fields, uint32_t count, MirTy target,
                              MirTyList *seen) {
  for (uint32_t index = 0; index < count; index++) {
    if (reaches_through(boxing, fields[index].ty, target, seen)) {
      return true;
    }
  }
  return false;
}

static bool reaches_in_alt(MirBoxing *boxing, const MirAltDef *def, MirTy target, MirTyList *seen) {
  for (uint32_t index = 0; index < def->ncases; index++) {
    if (reaches_in_fields(boxing, def->cases[index].fields, def->cases[index].nfields, target, seen)) {
      return true;
    }
  }
  return false;
}

static bool reaches_by_value_inner(MirBoxing *boxing, const MirTyData *data, MirTy target, MirTyList *seen) {
  const MirModule *module = boxing->module;
  switch ((MirTyKind)data->kind) {
  case MK_TYPE:
    return reaches_in_fields(boxing, module->type_defs.ptr[data->id].fields,
                             module->type_defs.ptr[data->id].nfields, target, seen);
  case MK_ALT:
    return reaches_in_alt(boxing, &module->alts.ptr[data->id], target, seen);
  case MK_OPT:
    return reaches_through(boxing, data->elem, target, seen);
  case MK_VOID: case MK_BOOL: case MK_INT: case MK_FLOAT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_FLOAT32: case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64: case MK_STR:
  case MK_BYTES: case MK_PTR: case MK_LIST: case MK_OBJ: case MK_FN: case MK_IFACE:
    return false;
  }
  return false;
}

static bool reaches_by_value(MirBoxing *boxing, MirTy from, MirTy target, MirTyList *seen) {
  if (boxing->depth >= MIR_LAYOUT_MAX_DEPTH) {
    boxing->failed = true;
    return false;
  }
  boxing->depth++;
  const bool found = reaches_by_value_inner(boxing, mir_ty_data(boxing->module, from), target, seen);
  boxing->depth--;
  return found;
}

/* Whether the type `target` contains itself by value, starting a fresh visit list. */
static bool contains_itself(MirBoxing *boxing, MirTy target) {
  MirTyList seen = {0};
  const bool found = reaches_by_value(boxing, target, target, &seen);
  mir_tylist_free(&seen);
  return found;
}

bool mir_boxing_alt(MirBoxing *boxing, uint32_t alt) {
  if (alt >= boxing->module->alts.len) {
    return false;
  }
  if (boxing->alts[alt] != 0) {
    return boxing->alts[alt] == 2;
  }
  boxing->alts[alt] = 1; /* provisional answer for cycles through other alternatives */
  const MirTyData key = {.kind = MK_ALT, .id = alt};
  MirTy type = 0;
  const bool boxed = mir_ty_find(boxing->module, &key, &type) && contains_itself(boxing, type);
  boxing->alts[alt] = boxed ? 2 : 1;
  return boxed;
}

bool mir_boxing_opt(MirBoxing *boxing, MirTy inner) {
  if (inner >= boxing->module->types.kinds.len) {
    return false;
  }
  if (boxing->opts[inner] != 0) {
    return boxing->opts[inner] == 2;
  }
  boxing->opts[inner] = 1;
  const MirTyData key = {.kind = MK_OPT, .elem = inner};
  MirTy type = 0;
  const bool boxed = mir_ty_find(boxing->module, &key, &type) && contains_itself(boxing, type);
  boxing->opts[inner] = boxed ? 2 : 1;
  return boxed;
}

bool mir_ty_opt_boxed(const MirModule *module, MirTy inner) {
  MirBoxing boxing;
  mir_boxing_init(&boxing, module);
  const bool boxed = mir_boxing_opt(&boxing, inner);
  mir_boxing_free(&boxing);
  return boxed;
}
