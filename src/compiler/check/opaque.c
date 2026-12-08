/* An `opaque` type or enum may be built, read, destructured and matched only in the module that declares it. */
#include "compiler/check/body.h"
#include "compiler/check/properties.h"

bool body_opaque_denied(Body *body, MsPos pos, MsTy ty, MsSpan what) {
  const MsDef *def = body_def(body, ty);
  if (!body_reports(body) || body->quiet || def == NULL || !ms_check_def_opaque(body->program, def)) {
    return false;
  }
  const MsSymbol *home = &body->program->symbols.ptr[def->symbol];
  if (home->module == body->module) {
    return false;
  }
  const MsSpan file = ms_names_span(body->program->names, body->program->modules.ptr[home->module].id);
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                   "%T is opaque outside %S: %S; use the functions %S exports",
                   ty, file, what, file);
  return true;
}
