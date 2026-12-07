/* compiler/check/call_internal.h: the call being checked, shared by calls.c, call_target.c and call_report.c. */
#ifndef MS_COMPILER_CHECK_CALL_INTERNAL_H
#define MS_COMPILER_CHECK_CALL_INTERNAL_H

#include "compiler/check/body.h"

typedef struct Target {
  MsRef ref;
  MsTy sig;               /* the function type called, receiver already bound */
  MsTyList vars;          /* owned: the type variables to infer, in declaration order */
  const MsParams *ast;    /* the declared parameters (for defaults), or NULL */
  uint32_t ast_module;
  const MsParams *names;  /* a declaration that only names the parameters (an operation's): it adds no defaults */
  const MsExpr *receiver; /* the written receiver of a method call */
  uint8_t receiver_flags; /* MS_PARAM_VAR or MS_PARAM_MOVE: how the method takes its receiver */
  MsStrBuild name_text;   /* owned: the callee as written, `values.map` */
  MsSpan name;
  MsTyList explicit_args; /* owned: written type arguments */
  MsTyList outer_vars;    /* owned: a method's receiver variables, which its type defaults may name */
  MsTyList outer_args;    /* owned: the receiver's type arguments for outer_vars */
  size_t nargs;           /* the written argument count, to choose between methods of one name */
  bool c_fn;              /* the callee is a `CFn[F]`: `sig` is `F`, and the callee keeps its own type */
  bool constructor;       /* a type's or case's constructor, or the prelude's ok, error or some: inference failures use its wording */
  MsTy nominal;           /* the type a constructor or case builds, else MS_TY_NONE */
  bool builtin;           /* a built-in type's constructor: its arguments are not matched to declared fields */
  size_t calls_mark;      /* where the facts' calls stood then */
  size_t journal;         /* where the body's journal of typed nodes stood when the call began */
} Target;

/* How a written argument was matched. */
typedef enum ArgState { ARG_MATCHED, ARG_EXTRA, ARG_UNKNOWN, ARG_DUPLICATE } ArgState;

typedef struct Matched {
  int32_t *slot;    /* the argument written for each parameter, or -1 */
  uint8_t *state;   /* ArgState of each written argument */
  size_t count;
  const MsTy *bound; /* the type arguments the arguments fixed so far, MS_TY_NONE for the rest; NULL when none */
} Matched;

/* The callee of a call (call_target.c): resolves `callee` into `target`, false when it is not a function. */
bool body_resolve_target(Body *body, const MsExpr *callee, MsTy expected, Target *target);
void body_target_free(Target *target);
/* A method of a nullable that `==`, `!=` and `or` replaced is reported with its rewrite as the fix. */
void body_reject_nullable_method(Body *body, const MsExpr *call, const Target *target);
const char *body_removed_nullable_method(MsSpan name);
void body_fix_removed_nullable_call(Body *body, const MsExpr *call);
/* `v.get()` on a local `v != null` shows present reads `v`; the fix says so. */
bool body_present_get(Body *body, const MsExpr *call, MsTy *result);
/* `l or d` where `l` is a plain value never falls back; the fix keeps `l`. */
bool body_redundant_or(Body *body, const MsExpr *expr);
void body_report_if_unwrap(Body *body, const MsStmt *stmt);
/* A constructor or case call of an opaque type outside its module is denied. */
void body_deny_opaque_build(Body *body, const MsExpr *call, const Target *target);
MsTy body_call_function_type(Body *body, const MsTyParamList *params, MsTy result, bool result_ref);

/* The written name of a parameter: the declaration's, since function types do not keep names in their identity. */
MsName target_param_name(const Body *body, const Target *target, size_t index);

/* Whether a parameter takes no label: a function value's, or one declared positional. */
bool target_positional(const Body *body, const Target *target, size_t index);

/* Reports the arguments that match no parameter and the parameters left without an argument, and types the
 * unmatched arguments. */
void body_report_arguments(Body *body, const Target *target, const MsExpr *call, const Matched *matched);
bool body_param_omittable(const Body *body, const MsParam *param);

#endif
