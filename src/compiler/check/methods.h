/* compiler/check/methods.h: the method table and what a type implements.
 *
 * A type's operations are its own methods (`fn Type.name(...)`); no declaration names the relationship to an
 * interface, a type satisfies an interface when its methods supply every operation with the interface's exact
 * signature (implements.c). ms_check_methods registers each module's methods; the table is read by the call
 * and conformance checks through ms_check_find_method and ms_check_implements.
 *
 * Ownership: the program owns the table and the variable lists of its entries. A match borrows from the table. */
#ifndef MS_COMPILER_CHECK_METHODS_H
#define MS_COMPILER_CHECK_METHODS_H

#include "base/strbuild.h"
#include "compiler/check/types.h"
#include "compiler/syntax/ast.h"

typedef struct MsCheckProgram MsCheckProgram;

/* One method of a type. `variables` are the receiver form's (the first `shared`) and then the method's own. */
typedef struct MsMethodEntry {
  MsName name;
  MsTy receiver; /* `Box[T]`, `Box[Int]`, `Point` */
  MsTy ty;       /* the signature, `Self` read as the receiver */
  MsTyList variables; /* owned */
  uint32_t shared;
  uint32_t module;
  const MsMethod *source;
  uint32_t default_iface; /* non-zero for an interface default method: the interface's symbol */
} MsMethodEntry;

MS_LIST_DEFINE(MsMethodList, ms_method_list, MsMethodEntry)

/* Method entries sorted by a key (stable, so declaration order within a key): the name, or the name and head. */
typedef struct MsMethodKey {
  uint64_t key;
  uint32_t entry;
} MsMethodKey;

MS_LIST_DEFINE(MsMethodKeyList, ms_method_key_list, MsMethodKey)

typedef struct MsMethodIndex {
  MsMethodKeyList by_name;
  uint32_t **by_decl; /* owned, with each row: per module, NULL or the node count, then per node the first entry declared there + 1 */
  size_t decl_modules;
  MsMethodKeyList by_head; /* by name << 32 | ms_check_method_head of the receiver */
  size_t indexed; /* the entries the lists cover */
} MsMethodIndex;

/* A receiver's head for method dispatch: its declaration for a nominal type, else its kind and builtin; a type
 * variable is MS_METHOD_HEAD_ANY, the head of a method any receiver reaches. */
enum { MS_METHOD_HEAD_ANY = 0 };
uint32_t ms_check_method_head(const MsCheckProgram *program, MsTy ty);
/* Visits the declared methods named `name` whose receiver has `head`, and with `any_head` those on any receiver,
 * in declaration order. */
typedef void (*MsMethodFn)(void *ctx, const MsMethodEntry *entry);
void ms_check_head_methods(const MsCheckProgram *program, MsName name, uint32_t head, bool any_head, MsMethodFn visit, void *ctx);

/* A method found for a receiver: an implemented method, or an operation of an interface. */
typedef struct MsMethodMatch {
  MsTy ty;                      /* the signature with the receiver's arguments bound */
  MsTy contract;                /* the interface of an operation, else MS_TY_NONE */
  const MsMethodEntry *entry;   /* the method, NULL for an interface operation */
  const MsOperation *operation; /* the operation, NULL for a method */
  bool native;                  /* the compiler or runtime provides it: `to_string`, a primitive's operation */
} MsMethodMatch;

MS_LIST_DEFINE(MsMethodMatchList, ms_method_match_list, MsMethodMatch)

/* Registers the methods `module` declares, reporting the faulty ones. Runs after ms_check_signatures. */
void ms_check_methods(MsCheckProgram *program, uint32_t module);
void ms_methods_free(MsMethodList *methods);
/* The method whose declaration is node `node` of module `module`, or NULL. */
const MsMethodEntry *ms_check_method_at(const MsCheckProgram *program, uint32_t module, uint32_t node);

/* Appends the methods named `name` that apply to `receiver` to `out`: its own methods whose receiver form
 * matches, the operation of an interface-typed receiver, and the operations of a type variable's bounds. */
void ms_check_find_source_method(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out);
void ms_check_find_method(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out);
MS_NODISCARD bool ms_check_infer_default_args(MsCheckProgram *program, const MsMethodEntry *entry, MsTy receiver, MsTy *bound);
MS_NODISCARD bool ms_check_bounds_satisfied(MsCheckProgram *program, const MsTy *variables, size_t count, const MsTy *bound);

/* Appends the operations `receiver` has without declaring them (implements.c). */
void ms_check_find_native(MsCheckProgram *program, MsTy receiver, MsName name, MsMethodMatchList *out);

/* Appends the names of a primitive's built-in operations (implements.c). */
bool ms_check_standard_operation(MsCheckProgram *program, MsName name, MsTy receiver);
void ms_check_native_names(MsCheckProgram *program, MsTy receiver, MsSpanList *out);

/* Matches `pattern` against `actual`, binding each of the `count` variables `vars[i]` to `bound[i]` (a slot
 * that holds MS_TY_NONE is free). Strict mode (`tolerant == false`) enforces parameter mode agreement. */
MS_NODISCARD bool ms_check_unify_ext(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count,
                                     MsTy *bound, bool tolerant);

static inline MS_NODISCARD bool ms_check_unify(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars,
                                               size_t count, MsTy *bound) {
  return ms_check_unify_ext(types, pattern, actual, vars, count, bound, false);
}

/* Whether everything `contract` asks for only reads the value: it has operations, and none answers a new value of
 * the implementing type. A borrow `&T` meets such a contract when `T` does. */
bool ms_check_contract_only_reads(MsCheckProgram *program, MsTy contract);

/* As `ms_check_unify`, for the receiver a method is declared on: `List[&T]` is only a list whose elements are
 * written as borrows, so a `List[String]` finds the methods of `List[T]` alone. */
MS_NODISCARD bool ms_check_unify_receiver(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound);

/* Whether `receiver` satisfies `contract`: it is the contract, a type variable bounded by it, a member of a
 * type set, a built-in comparable, or supplies every operation by its own methods. */
MS_NODISCARD bool ms_check_implements(MsCheckProgram *program, MsTy receiver, MsTy contract);

/* Whether `receiver`'s own methods supply every operation of `contract`. When one is missing or differs, appends
 * why (the first such operation) to `why` and returns false; returns false appending nothing when shape does not
 * apply (a variable receiver, a contract with no operations). */
MS_NODISCARD bool ms_check_shape_gap(MsCheckProgram *program, MsTy receiver, MsTy contract, MsStrBuild *why);

/* Whether every operation of `contract` that `receiver` declares matches the interface; an operation the receiver
 * leaves out is not a gap (an interface whose operations all default, such as TestHooks). */
MS_NODISCARD bool ms_check_shape_optional(MsCheckProgram *program, MsTy receiver, MsTy contract);

/* The operation `name` of interface `contract`, or NULL. */
const MsOperation *ms_check_find_operation(const MsCheckProgram *program, MsTy contract, MsName name);

/* The operation's signature as called on a value of type `implementor`: `Self` is the implementor and the
 * interface's type arguments are bound. */
const MsMethod *ms_check_operation_declaration(const MsCheckProgram *program, MsTy contract, const MsOperation *operation);
MsTy ms_check_operation_type(MsCheckProgram *program, MsTy contract, const MsOperation *operation, MsTy implementor);

/* Methods reachable from a dynamic call, interface view, or bounded instantiation. */
typedef struct MsConversion MsConversion;
typedef struct MsCall MsCall;
typedef void (*MsTargetFn)(void *ctx, uint32_t module, uint32_t node);
void ms_check_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx);
void ms_check_view_targets(const MsCheckProgram *program, const MsConversion *conversion, MsTargetFn visit, void *ctx);
void ms_check_instantiation_targets(const MsCheckProgram *program, const MsCall *call, MsTargetFn visit, void *ctx);

/* ---- compiler hook methods & Simd operator mapping (formerly hooks.h) ---- */
const char *ms_simd_binary_method(MsBinaryOp op);
const char *ms_simd_unary_method(MsUnaryOp op);

#define MS_HOOK_METHODS(X)                                                                                         \
  X(CLOSE, "close") X(DROP, "drop") X(CLONE, "clone") X(EQUALS, "equals") X(HASH, "hash") X(COMPARE, "compare") \
  X(TO_STRING, "to_string") X(TO_JSON, "to_json") X(ENTRIES, "entries") X(VALUES, "values") X(NEXT, "next")      \
  X(AT, "at") X(SET, "set") X(SLOT, "slot") X(ITERATE, "iterate")                                                \
  X(ADD, "add") X(SUBTRACT, "subtract") X(MULTIPLY, "multiply") X(DIVIDE, "divide") X(REMAINDER, "remainder")    \
  X(QUOTIENT, "quotient") X(MODULO, "modulo") X(EQUAL, "equal") X(NEGATE, "negate")                              \
  X(BEFORE_ALL, "before_all") X(BEFORE_EACH, "before_each") X(AFTER_EACH, "after_each") X(AFTER_ALL, "after_all")

typedef enum MsHook {
#define MS_HOOK_ENUM(id, text) MS_HOOK_##id,
  MS_HOOK_METHODS(MS_HOOK_ENUM)
#undef MS_HOOK_ENUM
  MS_HOOK_COUNT
} MsHook;

static inline const char *ms_hook_name(MsHook hook) {
  static const char *const names[MS_HOOK_COUNT] = {
#define MS_HOOK_TEXT(id, text) text,
      MS_HOOK_METHODS(MS_HOOK_TEXT)
#undef MS_HOOK_TEXT
  };
  return names[hook];
}

#define MS_ROOT_FUNCTIONS(X)                                                                                       \
  X("msstd_status_error") X("status_error_text") X("run_fixture_file") X("run_plain_file") X("run_test_files")  \
  X("run_bench_block") X("run_bench_fixture")

#endif
