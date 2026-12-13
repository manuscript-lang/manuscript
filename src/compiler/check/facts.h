/* compiler/check/facts.h: what the checker decided, as lowering reads it.
 *
 * One MsFacts per module (a source file), indexed by the dense node ids of that module's syntax tree
 * (compiler/syntax/ast.h). Every column has one entry per node, in node order, so a lookup is an array
 * read; a node a column does not apply to holds the zero value (MS_TY_NONE, MS_REF_NONE, ...). Calls,
 * conversions and constants are sparse and sit in side tables keyed by the node id they describe.
 *
 * Ownership: MsFacts and everything it points at is allocated from the program arena and lives as long as
 * the checked program. Lowering only reads it. */
#ifndef MS_COMPILER_CHECK_FACTS_H
#define MS_COMPILER_CHECK_FACTS_H

#include "base/intern.h"
#include "base/safe.h"
#include "compiler/check/types.h"

typedef uint32_t MsNode; /* a node id in one module's syntax tree; 0 is "no node" */

/* A node in a module of the program: the module's index and the node. */
typedef struct MsNodeRef {
  uint32_t module;
  MsNode node;
} MsNodeRef;

/* ---- 2. what a name resolves to ---- */

typedef enum MsRefKind {
  MS_REF_NONE,
  MS_REF_LOCAL,     /* a `let`/`var` binding or pattern binding: `local` is the dense local id */
  MS_REF_PARAM,     /* a parameter of the enclosing function: `local` is its index */
  MS_REF_FUNCTION,  /* a module-level function */
  MS_REF_METHOD,    /* a method of a type or an implemented interface */
  MS_REF_CONSTANT,  /* a module-level `let` */
  MS_REF_TYPE,      /* a type, alternative or interface name */
  MS_REF_CASE,      /* an alternative case: `index` is the case number */
  MS_REF_FIELD,     /* a record field: `index` is the field number */
  MS_REF_OPERATION, /* an interface operation: `index` is its position in the interface */
  MS_REF_NATIVE,    /* a bodiless standard declaration the compiler or runtime provides */
  MS_REF_MODULE     /* a module (an import alias) */
} MsRefKind;

typedef struct MsRef {
  MsRefKind kind;
  MsNodeRef decl; /* the declaration; for a native, its declaring node in the standard module */
  uint32_t local; /* local and param: the id within the enclosing function, dense from 0 */
  uint32_t index; /* case, field and operation number */
  MsTy owner;     /* method, field, case and operation: the receiver or declaring type */
} MsRef;

/* True when a member expression `ns.x` resolved to a module-level declaration rather than a receiver field/method. */
static inline bool ms_ref_is_namespace_target(const MsRef *ref) {
  return ref != NULL && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_CONSTANT ||
                         ref->kind == MS_REF_TYPE || (ref->kind == MS_REF_NATIVE && ref->owner == MS_TY_NONE));
}

/* ---- 3. calls ---- */

typedef enum MsArgSource {
  MS_ARG_WRITTEN,  /* the call wrote this argument: `node` is its expression */
  MS_ARG_DEFAULT,  /* the parameter's default expression, evaluated at the call: `node` is it */
  MS_ARG_OMITTED,  /* an omittable parameter left out; the value is "none" */
  MS_ARG_MISSING_VALUE /* `ok_or` on a nullable's cause left out: the `Error` "missing value at <file>:<line>" of the call */
} MsArgSource;

/* How one parameter of the callee is filled, in parameter order. */
typedef struct MsCallArg {
  MsArgSource source;
  MsNodeRef node; /* the argument or default expression; none when omitted */
  MsName label;   /* the label written at the call, or MS_NAME_EMPTY */
  uint8_t flags;  /* MS_PARAM_VAR / MS_PARAM_MOVE of the parameter, as the call passes it */
} MsCallArg;

typedef struct MsCall {
  MsNode node; /* the call expression */
  MsRef callee;
  MsTy callee_ty;         /* the callee's type with its type arguments applied */
  const MsTy *type_args;  /* type arguments inferred or written, in declaration order */
  uint32_t type_arg_count;
  const MsCallArg *args;  /* one per callee parameter, receiver first for a method */
  uint32_t arg_count;
  bool constructor; /* a type's or case's constructor, or the prelude's ok, error or some */
} MsCall;

/* ---- 4. conversions ---- */

typedef enum MsConversionKind {
  MS_CONV_INTERFACE_VIEW, /* a value seen as an interface it implements */
  MS_CONV_OPTIONAL_WRAP,  /* `T` to `T?` */
  MS_CONV_FUNCTION_VALUE, /* a function or lambda used as a function value */
  MS_CONV_NARROW,         /* a nullable local read as its payload where `v != null` holds: `T?` to `T` */
  MS_CONV_UINT_INDEX,     /* a UInt used as a subscript: the same word read as an Int, where one above Int's maximum faults */
  MS_CONV_DEREF,          /* a stored borrow read: `&T` to `T`, the value behind the pointer */
  MS_CONV_REF,            /* a place stored as a borrow: `T` to `&T`, the place's address */
  MS_CONV_SHARED_BORROW   /* a `Shared[T]` read transparently as `&T` through its cell pointer */
} MsConversionKind;

/* The conversion applied to the expression `node` to give it type `to` (its own type is `from`). */
typedef struct MsConversion {
  MsNode node;
  MsConversionKind kind;
  MsTy from;
  MsTy to;
} MsConversion;

/* ---- 5. ownership of uses ---- */

typedef enum MsUse {
  MS_USE_NONE,
  MS_USE_BORROW, /* read or passed by borrow; the binding stays live */
  MS_USE_MOVE,   /* ownership leaves the binding: it is consumed and not dropped here */
  MS_USE_CLONE   /* `.clone()`: a new owner; the binding stays live */
} MsUse;

/* ---- 6. closers ---- */

typedef enum MsCloserFlags {
  MS_CLOSER_CONSUMES = 2,    /* `fn move close`: the close takes the value, nothing is left to drop */
  MS_CLOSER_WRITES_BACK = 4, /* `fn var close`: the receiver lives in memory and the close changes it */
  MS_CLOSER_MOVED = 16,      /* a use moves the whole binding out of its scope */
  MS_CLOSER_PARTIAL = 32,    /* a field moves out alone, or a closure captures the binding */
  MS_CLOSER_GENERIC = 64,    /* its type mentions a type variable: whether it closes is decided per instance */
  MS_CLOSER_PARTS = 128,     /* no close of its own: the resources it holds close, last field first */
  MS_CLOSER_TAKEN = 256,     /* a call that returns a resource may take a part of it out (only a parts closer cares) */
  MS_CLOSER_DROP = 1024,     /* a `var` of any type: its slot drops what it holds, so a move out of it leaves nothing to drop */
  MS_CLOSER_MUTATED = 2048,  /* a member is assigned, or a `var` argument or mutating receiver changes it in place */
  MS_CLOSER_VAR = 8192,      /* a `var` binding: it lives in a slot, so a change in place goes through the slot */
  MS_CLOSER_FIELDS = 16384   /* the receiver of its own `close`: after the close ran, the resources its fields hold close */
} MsCloserFlags;

/* How a local binding or `move` parameter of a Closeable type is closed where its scope ends. `node` is its
 * binding site (the pattern node of a local, the parameter node, or the method node for a method's receiver),
 * `method` the declaration of its `close` method, as a METHOD callee names it. */
typedef struct MsCloser {
  MsNode node;
  MsRefKind ref_kind; /* MS_REF_LOCAL, or MS_REF_PARAM for a parameter or the receiver */
  uint32_t local;     /* its id within the enclosing function, as a reference to it says */
  MsNodeRef method;
  uint16_t flags; /* MsCloserFlags */
} MsCloser;

MS_LIST_DEFINE(MsCallList, ms_call_list, MsCall)
MS_LIST_DEFINE(MsConversionList, ms_conversion_list, MsConversion)
MS_LIST_DEFINE(MsCloserList, ms_closer_list, MsCloser)

/* The facts of one module. The node columns have `node_count` entries. */
typedef struct MsFacts {
  uint32_t module;
  uint32_t node_count;
  MsTy *types;      /* 1. the type of each expression, pattern and parameter node, after inference */
  MsRef *refs;      /* 2. what each NAME, MEMBER and callee node resolves to */
  uint8_t *uses;    /* 5. MsUse of each use of a local */
  uint8_t *last;    /* 5. a field read that moves: 1 when no later use of the name it reads from remains (own/moves.c) */
  MsCallList calls;             /* 3. sorted by node */
  uint32_t *call_at;            /* 3. owned: per node, its index in `calls` + 1, 0 for none; valid while calls.len == calls_indexed */
  size_t calls_indexed;
  MsConversionList conversions; /* 4. sorted by node */
  uint64_t *conversion_bits;    /* 4. owned: one bit per node, set when it has a conversion; valid while conversions.len == conversions_indexed */
  size_t conversions_indexed;
  MsCloserList closers;         /* 6. sorted by node; filled by the ownership pass (own/closers.c) */
  uint64_t *result_borrows; /* per function or method declaration node: bit i set when the result borrows position i (own/result_borrows.c) */
  uint32_t *local_counts; /* locals per function, indexed by the function declaration node id */
} MsFacts;

/* The type of `node`; MS_TY_NONE for a node that has none. */
static inline MsTy ms_facts_type(const MsFacts *facts, MsNode node) {
  return node < facts->node_count ? facts->types[node] : MS_TY_NONE;
}

static inline const MsRef *ms_facts_ref(const MsFacts *facts, MsNode node) {
  return node < facts->node_count ? &facts->refs[node] : NULL;
}

static inline MsUse ms_facts_use(const MsFacts *facts, MsNode node) {
  return node < facts->node_count ? (MsUse)facts->uses[node] : MS_USE_NONE;
}

/* The call or conversion recorded for `node`, or NULL. */
const MsCall *ms_facts_call(const MsFacts *facts, MsNode node);
const MsConversion *ms_facts_conversion(const MsFacts *facts, MsNode node);
/* The conversion of `kind` recorded for `node`, or NULL: a node can carry a read (`MS_CONV_NARROW`,
 * `MS_CONV_DEREF`) and then what its reader needs. `ms_facts_conversion` answers the last of them. */
const MsConversion *ms_facts_conversion_of(const MsFacts *facts, MsNode node, MsConversionKind kind);
/* The closer of the binding site `node`, or NULL when its type is not closed at scope end. */
const MsCloser *ms_facts_closer(const MsFacts *facts, MsNode node);

/* Building the tables (check.c); the module cache rebuilds them when it restores a module. */
void ms_facts_init(MsFacts *facts, MsArena *arena, uint32_t module, uint32_t node_count);
void ms_facts_add_call(MsFacts *facts, const MsCall *call);
void ms_facts_add_conversion(MsFacts *facts, const MsConversion *conversion);
void ms_facts_finish(MsFacts *facts);
/* Rebuilds `call_at` for the calls as they stand (sorted, one per node). */
void ms_facts_index_calls(MsFacts *facts);
/* Marks in `conversion_bits` the conversions added since the last call (the list sorted by node). */
void ms_facts_index_conversions(MsFacts *facts);

#endif
