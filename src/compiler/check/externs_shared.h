/* compiler/check/externs_shared.h: helpers of externs.c that externs_struct.c shares. */
#ifndef MS_CHECK_EXTERNS_SHARED_H
#define MS_CHECK_EXTERNS_SHARED_H

#include "compiler/check/body.h"

/* The C structs a search has passed through, innermost first. */
typedef struct Within {
  const MsDef *def;
  const struct Within *up;
} Within;

void externs_report(Body *body, MsPos pos, MsStrBuild text);
void externs_type_name(Body *body, MsStrBuild *out, MsTy ty);
bool externs_is_raw_ptr(const MsTyTable *types, MsTy ty);
bool externs_c_value(const Body *body, MsTy ty);
void externs_check_nested_ptr(Body *body, MsPos pos, MsTy ty);
/* Checks a bundled `extern fn` against the `ms-sig:` of the runtime native it calls. */
void externs_check_native_sig(Body *body, const MsDecl *decl, MsTy fn_ty);

#endif
