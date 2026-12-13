/* tooling/occurrence.h: the occurrence index: every resolved declaration and use in the user's modules, each with the
 * identity of what its name denotes, so that references, hover and rename group by declaration.
 *
 * Ownership: the index lives in the arena the caller gives; the program must outlive the index. */
#ifndef MS_TOOLING_OCCURRENCE_H
#define MS_TOOLING_OCCURRENCE_H

#include "compiler/check/program.h"
#include "tooling/avec.h"

/* What a name denotes, in the order the entries at one offset are listed. */
typedef enum MsIdentityKind {
  MS_ID_NONE,
  MS_ID_BINDING,        /* a local, a lambda parameter, a loop or match variable */
  MS_ID_TYPE_PARAMETER,
  MS_ID_CASE,           /* an enum case, or with `sub` one of its payload fields */
  MS_ID_FIELD,
  MS_ID_METHOD,
  MS_ID_NAMESPACE,      /* a module namespace alias (`import * as ns from "..."`) */
  MS_ID_NATIVE,         /* a standard name with no declaration to point at */
  MS_ID_OPERATION,      /* an interface operation, and every method that supplies it */
  MS_ID_PARAMETER,
  MS_ID_SYMBOL          /* a module-level type, function, constant or alias */
} MsIdentityKind;

/* Two names denote the same declaration when their identities are equal. Its names are interned per program, so compare
 * identities of two checked programs with ms_identity_equal, which compares the names as text. */
typedef struct MsIdentity {
  uint8_t kind;    /* MsIdentityKind */
  MsName file;     /* the file of the declaration (a member: of its type); MS_NAME_EMPTY for a native and its members */
  uint32_t offset; /* where the declaration starts in `file`; a binding's node */
  uint32_t index;  /* a parameter's position; a binding's local id */
  MsName owner;    /* a field or case of a type with no declaration: the type */
  MsName name;     /* native, field, case and operation: the name */
  MsName sub;      /* a case's payload field */
} MsIdentity;

/* Whether `a` (its names in `names`) and `b` (its names in `other`) denote the same declaration. */
bool ms_identity_equal(const MsNames *names, const MsIdentity *a, const MsNames *other, const MsIdentity *b);

typedef struct MsOccurrence {
  MsIdentity id;
  MsSpan name;     /* the written name */
  uint32_t module; /* index in the program's modules */
  uint32_t offset, end; /* byte range of the name */
  bool declaration;
  bool write;
  MsTy ty;         /* MS_TY_NONE when the checker has no type for it */
  MsSymbolId symbol; /* the module symbol it denotes, or 0 */
} MsOccurrence;

MS_AVEC(MsOccurrences, ms_occurrences, MsOccurrence)

/* One written type of a user module: where its name starts and what it resolved to, `Int` and type variables included. */
typedef struct MsWrittenType {
  uint32_t module, offset;
  MsTy ty;
} MsWrittenType;

MS_AVEC(MsWrittenTypes, ms_written_types, MsWrittenType)

/* The index of the user's modules, sorted by file name, offset and identity, one entry per (file, offset, identity);
 * and every written type of those modules whose type resolved, in `written` when it is not NULL. The program must
 * have been checked without the module cache, which keeps no name sites. */
MsOccurrences ms_occurrence_index(MsArena *arena, MsCheckProgram *program, MsWrittenTypes *written);

/* The first entry of `module` whose name covers the byte `offset`, or NULL. */
const MsOccurrence *ms_occurrence_at(const MsCheckProgram *program, const MsOccurrences *index, uint32_t module, size_t offset);

/* The method a METHOD identity of this program names, or NULL. */
const MsMethodEntry *ms_occurrence_method(const MsCheckProgram *program, const MsIdentity *id);

/* The zero-based line and UTF-16 column of the byte `offset` of `source`. */
void ms_source_position(MsSpan source, size_t offset, size_t *line, size_t *column);

#endif
