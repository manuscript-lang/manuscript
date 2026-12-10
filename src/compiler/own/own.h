/* compiler/own/own.h: ownership checking entry point and lowering query API. */
#ifndef MS_COMPILER_OWN_OWN_H
#define MS_COMPILER_OWN_OWN_H

#include <stdbool.h>

#include "base/cache.h"
#include "compiler/check/program.h"
#include "compiler/syntax/ast.h"

typedef struct MsOwnCacheOptions {
  MsCache *cache;
  bool defer_prune;
  MsStrBuild *keep_keys; /* optional: appended with MS_CACHE_KEY_LEN chunks */
  bool *any_stored;      /* optional: set true when any entry is stored */
} MsOwnCacheOptions;

void ms_own_check(MsCheckProgram *program);
void ms_own_check_cached(MsCheckProgram *program, const MsOwnCacheOptions *options);

/* ---- closers & generic moves ---- */

bool ms_own_closer_of(MsCheckProgram *program, MsTy ty, MsCloser *out);
bool ms_own_moves_instance(MsCheckProgram *program, uint32_t module, MsNode node, const MsFunc *func, const MsTy *vars,
                           const MsTy *args, uint32_t count, MsPos *at, MsName *who);

/* ---- entry reads, look fields & parameter modes ---- */

MsTy ms_own_read_type(const MsFacts *facts, const MsExpr *expr);
bool ms_own_call_never(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr);
bool ms_own_entry_read_parts(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *place, MsExpr **container,
                             MsExpr **key);
bool ms_own_probe_parts(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt, MsExpr **container,
                        MsExpr **key);

bool ms_own_look_field(const MsCheckProgram *program, const MsCall *call, uint32_t index);
bool ms_own_look_carrier(const MsCheckProgram *program, const MsCall *call, uint32_t index);
bool ms_own_look_member(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *member);
bool ms_own_look_record(const MsCheckProgram *program, MsTy ty);


/* ---- result borrows & callee lookup ---- */

#define MS_RESULT_BORROWED UINT64_C(0x8000000000000000)

typedef enum MsNativeGet { MS_NATIVE_GET_NONE, MS_NATIVE_GET_LIST, MS_NATIVE_GET_MAP, MS_NATIVE_GET_PAYLOAD } MsNativeGet;

/* Whether the declaration of the method `call` names writes `&` in its result (`&String`, `List[&String]`): the result
 * views the receiver rather than owning a copy. */
bool ms_own_result_is_view(const MsCheckProgram *program, const MsCall *call);
uint64_t ms_own_result_borrow_mask(const MsCheckProgram *program, uint32_t module, MsNode node);
bool ms_own_written_ok_is_ref(const MsCheckProgram *program, const MsTypeRef *result);
/* Whether the declaration of `callee` writes `&` anywhere in its result (`List[&String]`). */
bool ms_own_declared_view_result(const MsCheckProgram *program, const MsRef *callee);
bool ms_own_declared_ref_result(const MsCheckProgram *program, const MsRef *callee);
bool ms_own_result_is_borrowed(const MsCheckProgram *program, uint32_t module, MsNode node);
bool ms_own_call_borrows(const MsCheckProgram *program, const MsCall *call, uint32_t position);
MsNativeGet ms_own_native_get(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call);
const MsFunc *ms_own_find_func(const MsCheckProgram *program, const MsRef *ref);
/* Whether the borrowing call `call` names a real part of its held arguments, so that it can be changed in place
 * when those arguments are `var` places (places.c). */
/* How a function written with a body gives its borrowed result: not as an address, as the address of the part
 * (`&T`), or as that address or a null one (`&T?`). */
typedef enum MsPlaceResult { MS_PLACE_NONE, MS_PLACE_PART, MS_PLACE_NULLABLE } MsPlaceResult;
/* The declaration an interface operation call names. */
const MsFunc *ms_own_operation_func(const MsCheckProgram *program, const MsRef *ref);
/* What a result written `result` in a function of type `declared` is, from the signature alone. */
MsPlaceResult ms_own_written_place(const MsCheckProgram *program, MsTy declared, const MsTypeRef *result);
MsPlaceResult ms_own_place_result(const MsCheckProgram *program, uint32_t module, uint32_t node, const MsFunc *func);
MsPlaceResult ms_own_call_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call);
bool ms_own_call_is_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call);
bool ms_own_call_answers(const MsCheckProgram *program, const MsCall *call, bool *whole, bool *payload, uint32_t *local);
bool ms_own_call_takes_receiver(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call);

#endif
