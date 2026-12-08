/* compiler/own/class.c: value classes of types. */
#include "compiler/own/class.h"

#include "compiler/check/properties.h"

#define MS_CLASS_ACTIVE 255

MsClassifier ms_class_new(MsCheckProgram *program) {
  return (MsClassifier){.program = program};
}

void ms_class_free(MsClassifier *classifier) {
  ms_class_memo_free(&classifier->memo);
}

static MsClass class_in(MsClassifier *classifier, MsTy ty);

/* A Decimal or a C pointer (`Ptr`/`ConstPtr`/`CFn`) is a plain copy word; collections move. */
static MsClass native_class(const MsTyTable *table, MsTy ty) {
  if (ms_ty_is(table, ty, MS_BUILTIN_Decimal) || ms_ty_is(table, ty, MS_BUILTIN_Ptr) ||
      ms_ty_is(table, ty, MS_BUILTIN_ConstPtr) || ms_ty_is(table, ty, MS_BUILTIN_CFn)) {
    return MS_CLASS_COPY;
  }
  return MS_CLASS_MOVE;
}

/* The class of one payload slot of `ty`, with the type's arguments substituted. */
static MsClass slot_class(MsClassifier *classifier, const MsDef *def, MsTy ty, MsTy slot) {
  MsTyTable *table = &classifier->program->types;
  const size_t count = def->variables.len < ms_ty_arg_count(table, ty) ? def->variables.len
                                                                       : ms_ty_arg_count(table, ty);
  const MsTy substituted = ms_ty_subst(table, slot, def->variables.ptr, ms_ty_args(table, ty), count);
  return class_in(classifier, substituted);
}

/* An alternative of plain-copy cases is Copy; any moving payload makes it Move. */
static MsClass alt_class(MsClassifier *classifier, MsTy ty) {
  const MsDef *def = ms_defs_get(&classifier->program->defs, classifier->program->types.rows.ptr[ty].def);
  for (size_t index = 0; index < def->cases.len; index++) {
    const MsTyCase *alternative = &def->cases.ptr[index];
    for (size_t at = 0; at < alternative->fields.len; at++) {
      if (slot_class(classifier, def, ty, alternative->fields.ptr[at].ty) != MS_CLASS_COPY) {
        return MS_CLASS_MOVE;
      }
    }
  }
  return MS_CLASS_COPY;
}

static MsClass compute(MsClassifier *classifier, MsTy ty) {
  const MsTyTable *table = &classifier->program->types;
  switch (ms_ty_kind(table, ty)) {
  case MS_TY_PRIMITIVE:
    return ms_ty_is(table, ty, MS_BUILTIN_String) ? MS_CLASS_MOVE : MS_CLASS_COPY;
  case MS_TY_INVALID:
    return MS_CLASS_COPY;
  case MS_TY_VARIABLE:
  case MS_TY_CONTRACT:
  case MS_TY_FUNCTION:
  case MS_TY_TYPE:
    return MS_CLASS_MOVE;
  case MS_TY_NATIVE:
    return native_class(table, ty);
  case MS_TY_ALTERNATIVE:
    return alt_class(classifier, ty);
  }
  return MS_CLASS_MOVE;
}

static uint8_t *memo_slot(MsClassifier *classifier, MsTy ty) {
  const size_t rows = classifier->program->types.rows.len;
  const size_t known = classifier->memo.len;
  if (known < rows) {
    uint8_t *added = ms_class_memo_extend(&classifier->memo, rows - known);
    for (size_t index = 0; index < rows - known; index++) {
      added[index] = 0;
    }
  }
  return &classifier->memo.ptr[ty];
}

static MsClass class_in(MsClassifier *classifier, MsTy ty) {
  uint8_t *slot = memo_slot(classifier, ty);
  if (*slot == MS_CLASS_ACTIVE) {
    classifier->cuts++; /* a type containing itself is boxed: it cannot be copied implicitly */
    return MS_CLASS_MOVE;
  }
  if (*slot != 0) {
    return (MsClass)(*slot - 1);
  }
  const uint32_t cuts_before = classifier->cuts;
  *slot = MS_CLASS_ACTIVE;
  classifier->depth++;
  const MsClass class = compute(classifier, ty);
  classifier->depth--;
  slot = memo_slot(classifier, ty);
  *slot = classifier->depth == 0 || classifier->cuts == cuts_before ? (uint8_t)(class + 1) : 0;
  return class;
}

MsClass ms_class_of(MsClassifier *classifier, MsTy ty) {
  return class_in(classifier, ty);
}

bool ms_class_owns_memory(const MsFacts *facts, MsClassifier *classifier, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(facts, expr->id);
  return ty != MS_TY_NONE && ms_class_of(classifier, ty) != MS_CLASS_COPY;
}

static bool holds_memory_depth(MsClassifier *classifier, MsTy ty, uint32_t depth) {
  MsCheckProgram *program = classifier->program;
  if (ty == MS_TY_NONE || ms_class_of(classifier, ty) == MS_CLASS_COPY) {
    return false;
  }
  const MsTyKind kind = ms_ty_kind(&program->types, ty);
  const MsDef *def = kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE ? ms_check_def_of(program, ty) : NULL;
  if (def == NULL || depth > 8 || (kind == MS_TY_TYPE && ms_ty_builtin(&program->types, ty) != MS_BUILTIN_NONE)) {
    return true;
  }
  for (size_t i = 0; i < def->fields.len; i++) {
    if (holds_memory_depth(classifier, ms_check_part_type(program, ty, def, def->fields.ptr[i].ty), depth + 1)) {
      return true;
    }
  }
  for (size_t i = 0; i < def->cases.len; i++) {
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) {
      if (holds_memory_depth(classifier, ms_check_part_type(program, ty, def, def->cases.ptr[i].fields.ptr[at].ty), depth + 1)) {
        return true;
      }
    }
  }
  return false;
}

bool ms_class_holds_memory(MsClassifier *classifier, MsTy ty) {
  return holds_memory_depth(classifier, ty, 0);
}
