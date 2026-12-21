/* tooling/effects_reach.h: declared effects and effect reachability over a checked program.
 *
 * Callables are functions, methods, types, and constants whose edges are referenced callables (calls,
 * function values, closure bodies, interface views, and bounded generic instantiations). A callable declaring
 * `// ms: effect NAME` shields callers behind its declared names; project callables require `allow_effect`
 * scopes (and package manifest caps) for every effect they reach.
 *
 * Ownership: every output array and span lives in the arena passed to ms_check_effects; the program must
 * outlive the result. */
#ifndef MS_TOOLING_EFFECTS_REACH_H
#define MS_TOOLING_EFFECTS_REACH_H

#include "base/arena.h"
#include "base/strbuild.h"
#include "compiler/syntax/pos.h"

typedef struct MsCheckProgram MsCheckProgram;

/* Purity tier of a callable, derived from declared effects and indirect capability calls. */
typedef enum MsPurity {
  MS_PURITY_PURE,         /* no effects, no dynamic interface/closure calls, no FFI */
  MS_PURITY_AMBIENT_PURE, /* no ambient effects, but invokes a capability interface or function value */
  MS_PURITY_EFFECTFUL     /* reaches one or more declared effects */
} MsPurity;

/* A project callable that reaches an effect no scope permits. */
typedef struct MsReachViolation {
  MsName file;
  MsPos pos;      /* the first reference in the callable that brings the effect in */
  MsPos decl_pos; /* position of the violating callable's declaration */
  MsSpan effect;
  const MsSpan *path; /* labels from the violating callable down to the one that declares the effect */
  uint32_t path_count;
  bool package_cap; /* true when the fetched package's ms.toml cap blocked this effect */
  bool file_header; /* true when the file's leading allow_effect header blocked this effect */
} MsReachViolation;

/* A malformed, reserved, or widening `// ms:` directive in user source. */
typedef struct MsEffectDirectiveIssue {
  MsName file;
  MsPos pos;
  MsSpan message;
} MsEffectDirectiveIssue;

typedef struct MsEffectNames {
  const MsSpan *names; /* sorted */
  uint32_t count;
} MsEffectNames;

typedef struct MsReach {
  uint32_t node_count;
  const uint32_t *node_modules; /* per node: declaring module index */
  const uint32_t *node_decls;   /* per node: declaring AST node id */
  MsEffectNames *declared; /* per node: the effects callers see, sorted by name */
  MsEffectNames *permits;  /* per node: the `allow_effect` patterns of a project callable's own scope, as written */
  MsPurity *purity;        /* per node: purity tier */
  const MsReachViolation *violations; /* in node order, then effect order */
  uint32_t violation_count;
  const MsEffectDirectiveIssue *directive_issues;
  uint32_t directive_issue_count;
} MsReach;

/* Runs the effects scan after ms_check_graph. */
MsReach ms_check_effects(const MsCheckProgram *program, MsArena *arena);

/* Returns the node index for `(module, decl_node)`, or UINT32_MAX when absent. */
uint32_t ms_reach_find(const MsReach *reach, uint32_t module, uint32_t decl_node);

/* The text of one violation as `ms check --only lint` words it, without file position: "`f` reaches e: f -> g; ...". */
void ms_effect_message(MsStrBuild *out, MsSpan label, const MsReachViolation *violation);

#endif
