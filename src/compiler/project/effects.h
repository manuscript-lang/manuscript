/* compiler/project/effects.h: canonical standard-library effect vocabulary and pattern validation/matching. */
#ifndef MS_COMPILER_PROJECT_EFFECTS_H
#define MS_COMPILER_PROJECT_EFFECTS_H

#include <stdbool.h>

#include "base/string.h"

/* True when `name` is a concrete dot-separated effect name (`db.write`, `std.fs.read`, `ffi`): no wildcards or spaces. */
bool ms_effect_valid_name(MsSpan name);

/* True when `pattern` is `*`, `<name>.*`, `*.<segment>`, or a concrete `<name>`. */
bool ms_effect_valid_pattern(MsSpan pattern);

/* True when `pattern` permits concrete `effect`. */
bool ms_effect_matches(MsSpan pattern, MsSpan effect);

/* True when `broad` permits every concrete effect that `narrow` permits. */
bool ms_effect_pattern_covers(MsSpan broad, MsSpan narrow);

/* True when `effect` is `ffi` or one of the canonical `std.*` standard-library effects. */
bool ms_effect_is_canonical(MsSpan effect);

/* True when `pattern` does not start with `std.`, or matches at least one canonical `std.*` effect. */
bool ms_effect_std_pattern_known(MsSpan pattern);

#endif
