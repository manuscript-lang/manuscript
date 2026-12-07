/* compiler/mir/mir_codec.h: a lossless binary form of a whole MirModule, for the build cache. Encoding a module and
 * decoding the bytes gives a module that prints identically and encodes to the same bytes, so the bytes also
 * serve as a canonical key for the module's content. The form is private to one compiler build: the header
 * carries a version and the sizes of the structures it copies, and a mismatch decodes as a failure. */
#ifndef MS_COMPILER_MIR_MIR_CODEC_H
#define MS_COMPILER_MIR_MIR_CODEC_H

#include "base/strbuild.h"
#include "compiler/mir/mir.h"

/* Appends the module's bytes to `out`. The module must not be layered over a base name table. */
void mir_encode(const MirModule *module, MsStrBuild *out);

/* Reads `bytes` into a fresh module (the caller frees it with `mir_module_free`). False, with the reason in `why`
 * and `*module` freed, when the bytes are not a module this build wrote or are cut short. */
MS_NODISCARD bool mir_decode(MsSpan bytes, MirModule *module, MsStrBuild *why);

#endif
