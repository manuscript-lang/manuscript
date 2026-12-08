/* cli/link_manifest.h: `.mslink` v2 program link manifests (with test/bench names) and `ms build` output stamps. */
#ifndef MS_CLI_LINK_MANIFEST_H
#define MS_CLI_LINK_MANIFEST_H

#include "base/arena.h"
#include "base/cache.h"
#include "compiler/project/project.h"

typedef struct MsLinkKeyOptions {
  const MsGraph *graph;
  MsSpan compiler_id;
  MsSpan backend_path;
  MsSpan triple;
  uint32_t build_type;
  bool is_cranelift;
  bool tests;
  bool bench;
  bool count_ops;
  uint32_t wide_leaves;
  bool poison_slots;
  uint32_t units;
  uint64_t unit_bytes;
} MsLinkKeyOptions;

/* Computes the 32-hex program link manifest key over the loaded project graph, build flags, optimizer config, and
 * tool IDs. */
MS_NONNULL void ms_cli_link_manifest_key(const MsLinkKeyOptions *opts, uint8_t out_key[MS_CACHE_KEY_LEN]);

/* Encodes an ordered list of 32-hex object keys and optional test/bench names into a `mslink-v2` payload. */
void ms_cli_encode_link_manifest(const uint8_t (*obj_keys)[MS_CACHE_KEY_LEN], uint32_t count,
                                 const MsSpan *test_names, size_t test_count, MsStrBuild *out);

/* Decodes a `mslink-v2` payload into a newly allocated array of 32-hex object keys (caller frees with `ms_free`)
 * and optional arena-copied test/bench names (when `arena != NULL && out_tests != NULL`). */
MS_NODISCARD bool ms_cli_decode_link_manifest(MsSpan bytes, uint8_t (**out_keys)[MS_CACHE_KEY_LEN],
                                              uint32_t *out_count, MsArena *arena, MsSpanList *out_tests);

typedef struct MsOutputStampInputs {
  const uint8_t *link_key; /* MS_CACHE_KEY_LEN bytes */
  MsSpan lld;
  MsSpan files;
  MsSpan runtime;
  const MsGraph *graph;
  const MsSpan *extra_link;
  size_t extra_link_count;
  bool static_libc;
  bool strip;
  bool quick;
  MsSpan output;
} MsOutputStampInputs;

/* True when `inputs->output` already exists on disk and its size, mtime, and full link-input fingerprint match
 * the stored `.stamp` in `cache`. Writes the 32-hex stamp key into `out_stamp_key` if non-NULL. */
MS_NODISCARD bool ms_cli_output_stamp_hit(const MsCache *cache, const MsOutputStampInputs *inputs,
                                          uint8_t out_stamp_key[MS_CACHE_KEY_LEN]);

/* Records an atomic `.stamp` in `cache` for a freshly linked non-temporary executable at `inputs->output`.
 * Writes the 32-hex stamp key into `out_stamp_key` if non-NULL. Returns true when stored. */
bool ms_cli_output_stamp_save(MsCache *cache, const MsOutputStampInputs *inputs,
                              uint8_t out_stamp_key[MS_CACHE_KEY_LEN]);

#endif
