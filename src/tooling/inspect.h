/* tooling/inspect.h: the entities and effects of a checked program, used by search and LSP hover.
 *
 * Ownership: every text lives in the arena the caller gives; the program must outlive the inspection. */
#ifndef MS_TOOLING_INSPECT_H
#define MS_TOOLING_INSPECT_H

#include "base/arena.h"
#include "base/intern.h"
#include "base/message.h"
#include "base/list.h"
#include "tooling/effects_reach.h"
#include "compiler/check/program.h"

/* A declaration or method. `id` is `file#kind#name`; a method's is `file#method#offset`. */
typedef struct MsEntity {
  MsSpan id, checker_id, kind, name, ty, file;
  MsPos pos;
  bool exported;
  MsPurity purity;
  MsSpanList effects; /* declared effects the callable performs or reaches, sorted */
  MsSpanList permits; /* the `allow_effect` patterns of the callable's own scope, as written */
} MsEntity;

MS_LIST_DEFINE(MsEntityList, ms_entity_list, MsEntity)

typedef struct MsInspection {
  MsEntityList entities;  /* sorted by id */
} MsInspection;

/* Collects the project's modules; with `std` the bundled standard library's too. */
void ms_inspect_collect(MsArena *arena, const MsCheckProgram *program, bool std, MsInspection *out);

void ms_inspection_free(MsInspection *inspection);

#endif
