/* base/path.h: path text by span. Paths are UTF-8 and use `/` as the separator on every host. */
#ifndef MS_BASE_PATH_H
#define MS_BASE_PATH_H

#include "base/strbuild.h"

/* Appends `left`, a separator unless `left` is empty or ends in one, then `right`. */
void ms_path_append_joined(MsStrBuild *out, MsSpan left, MsSpan right);
/* The final component of `path`. */
MsSpan ms_path_file_name(MsSpan path);
/* Everything before the final component, without the separator; empty when there is none. */
MsSpan ms_path_parent(MsSpan path);

/* The byte between the paths of a list such as `PATH`. */
#if defined(_WIN32)
enum { MS_PATH_LIST_SEPARATOR = ';' };
#else
enum { MS_PATH_LIST_SEPARATOR = ':' };
#endif

/* Steps through such a list: the next path that is not empty, from `*at` on. False at the end. */
MS_NODISCARD static inline bool ms_path_list_next(MsSpan list, size_t *at, MsSpan *path) {
  while (*at < list.len) {
    const size_t start = *at;
    while (*at < list.len && list.ptr[*at] != MS_PATH_LIST_SEPARATOR) (*at)++;
    *path = ms_span_of(list.ptr + start, *at - start);
    (*at)++;
    if (path->len != 0) return true;
  }
  return false;
}

/* Rewrites a path the host returned (`uv_cwd`, `uv_fs_realpath`, `uv_os_tmpdir`) in place to this module's `/`-separated
 * form. The only place the host's separator is known. */
void ms_path_from_os(char *text, size_t size);

/* Lexical path operations as Go's path/filepath does them, with `/` the only separator. */

/* Path rules: a Windows host also knows drives (`D:/x`), UNC and verbatim volumes and accepts `\` as a separator;
 * every result is written with `/` (a verbatim `\\?\` path keeps its backslashes). One implementation, path_rules.c,
 * serves the toolchain and @std/fs. */
typedef enum MsPathRules { MS_PATH_RULES_UNIX, MS_PATH_RULES_WINDOWS } MsPathRules;

/* The same by the host's rules. */
bool ms_path_is_separator(uint8_t byte);
bool ms_path_is_absolute(MsSpan path);
void ms_path_clean(MsStrBuild *out, MsSpan path);
void ms_path_join(MsSpan first, MsSpan second, MsStrBuild *out);
MsSpan ms_path_base(MsSpan path);
void ms_path_dir(MsSpan path, MsStrBuild *out);
/* The suffix from the last dot of the final element ("" when none). */
MsSpan ms_path_ext(MsSpan path);
/* Appends the cleaned path of `target` relative to `base`; false when it cannot be made relative (one is
 * absolute and the other is not). */
MS_NODISCARD bool ms_path_relative(MsStrBuild *out, MsSpan base, MsSpan target);
/* Whether a relative path leaves its base directory. */
bool ms_path_escapes(MsSpan relative);

#endif
