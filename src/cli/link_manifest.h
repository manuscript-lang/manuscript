/* cli/link_manifest.h: the program link manifest, the list of object keys one whole-program build linked. A build
 * whose program key (`ms_cli_program_key`) has a manifest whose objects are all still cached goes straight to the
 * linker. */
#ifndef MS_CLI_LINK_MANIFEST_H
#define MS_CLI_LINK_MANIFEST_H

#include "base/cache.h"

typedef uint8_t MsObjectKey[MS_CACHE_KEY_LEN];

/* Appends the text of the manifest for `count` (at least 1) object keys, in link order: `MSLK1 <count>`, then one
 * key per line. */
void ms_link_manifest_format(const MsObjectKey *keys, uint32_t count, MsStrBuild *out);

/* Parses `text` into `*keys` (allocated; the caller frees it) and `*count`. False for anything but a manifest of at
 * least one 32-hex key per line, with nothing after it, so a damaged file is a miss. */
MS_NODISCARD bool ms_link_manifest_parse(MsSpan text, MsObjectKey **keys, uint32_t *count);

#endif
