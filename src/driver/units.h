/* driver/units.h: a Debug build as units, one object per module. */
#ifndef MS_DRIVER_UNITS_H
#define MS_DRIVER_UNITS_H

#include "driver/backend.h"

/* A Debug build of the program from the `main` of `entry_module`: every module the entry reaches is a unit with an
 * object of its own, which defines the functions the other units call in it. A unit whose object is in the cache is
 * not lowered: what it calls in other units is kept beside the object. */
bool ms_units_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options,
                      BackendProgram *out, MsStrBuild *why);

#endif
