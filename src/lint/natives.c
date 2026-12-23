/* Owns the native-entry rule of ms_lint (see lint.h).
 *
 * The runtime builds without -Wmissing-prototypes: a native that only Manuscript calls has its contract in the
 * `extern fn` of src/stdlib, not in a C prototype. This rule keeps what the warning guarded. A function under
 * src/runtime that is not static must be a program entry (msrt_*, msstd_*), an `extern fn` of the standard library,
 * `main`, or declared in a header the file includes, directly or through other headers: otherwise it should be
 * static, or its header declaration is out of reach and its signature could drift unseen. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#include "lint/lint.h"
#include "lint/text.h"

enum { LINE_LENGTH = 4096, NAME_LENGTH = 96 };

typedef struct Name {
  char text[NAME_LENGTH];
  size_t header; /* index into headers, or SIZE_MAX for an `extern fn` */
} Name;

typedef struct Header {
  char path[LINT_PATH_LENGTH];
  size_t *includes; /* indices into headers */
  size_t include_count;
} Header;

static Name *names;
static size_t name_count;
static Header *headers;
static size_t header_count;

/* Room for one more item: capacity starts at 8 and doubles whenever `count` reaches a power of two from 8 up. */
static void *grow(void *items, size_t count, size_t size) {
  if (count != 0 && (count < 8 || (count & (count - 1)) != 0)) return items;
  void *bigger = realloc(items, (count == 0 ? 8 : count * 2) * size);
  if (bigger == NULL) abort();
  return bigger;
}

static size_t header_index(const char *path) {
  for (size_t at = 0; at < header_count; at++)
    if (lint_text_equal(headers[at].path, path)) return at;
  headers = grow(headers, header_count, sizeof *headers);
  Header *h = &headers[header_count];
  *h = (Header){.includes = NULL, .include_count = 0};
  (void)snprintf(h->path, sizeof h->path, "%s", path);
  return header_count++;
}

static void add_name(const char *start, size_t length, size_t header) {
  names = grow(names, name_count, sizeof *names);
  (void)snprintf(names[name_count].text, NAME_LENGTH, "%.*s", (int)length, start);
  names[name_count++].header = header;
}

/* The include target of `line` as a repository path (`src/...`), or false. */
static bool include_target(const char *line, char *out, size_t size) {
  const char *directive = "#include \"";
  if (!lint_text_starts_with(line, directive)) return false;
  const char *target = line + lint_text_length(directive);
  size_t length = 0;
  while (target[length] != '\0' && target[length] != '"') length++;
  (void)snprintf(out, size, "src/%.*s", (int)length, target);
  return true;
}

typedef struct First {
  const char *start;
  size_t length;
  bool is_static;
} First;

static bool has_lower(const char *start, size_t length) {
  for (size_t at = 0; at < length; at++)
    if (start[at] >= 'a' && start[at] <= 'z') return true;
  return false;
}

/* Keeps the first call-shaped word that is not a macro (all capitals) or reserved (leading underscore). */
static void first_call(void *opaque, const char *start, size_t length, bool followed_by_call) {
  First *first = opaque;
  if (first->start != NULL) return;
  if (length == 6 && lint_text_starts_with(start, "static")) first->is_static = true;
  if (followed_by_call && start[0] != '_' && has_lower(start, length)) {
    first->start = start;
    first->length = length;
  }
}

/* The function a line at the left margin declares or defines, if any, and whether it is static. */
static bool declared_name(const char *line, First *out) {
  const bool margin = (line[0] >= 'a' && line[0] <= 'z') || (line[0] >= 'A' && line[0] <= 'Z');
  if (!margin || lint_text_starts_with(line, "typedef ")) return false;
  *out = (First){NULL, 0, false};
  lint_scan_words(line, first_call, out);
  return out->start != NULL;
}

static FILE *open_in(const Lint *lint, const char *path) {
  char full[LINT_PATH_LENGTH];
  (void)snprintf(full, sizeof full, "%s/%s", lint->root, path);
  return fopen(full, "r");
}

static void collect_header(const Lint *lint, const char *path) {
  FILE *file = open_in(lint, path);
  if (file == NULL) return;
  const size_t self = header_index(path);
  char line[LINE_LENGTH], target[LINT_PATH_LENGTH];
  First first;
  while (fgets(line, sizeof line, file) != NULL) {
    lint_text_chomp(line);
    if (include_target(line, target, sizeof target)) {
      const size_t to = header_index(target);
      Header *h = &headers[self];
      h->includes = grow(h->includes, h->include_count, sizeof *h->includes);
      h->includes[h->include_count++] = to;
    } else if (declared_name(line, &first)) {
      add_name(first.start, first.length, self);
    }
  }
  (void)fclose(file);
}

static void collect_externs(const Lint *lint, const char *path) {
  FILE *file = open_in(lint, path);
  if (file == NULL) return;
  char line[LINE_LENGTH];
  while (fgets(line, sizeof line, file) != NULL) {
    const char *at = line;
    while (*at == ' ' || *at == '\t') at++;
    if (lint_text_starts_with(at, "export ")) at += 7;
    if (!lint_text_starts_with(at, "extern fn ")) continue;
    at += 10;
    size_t length = 0;
    while (at[length] != '\0' && at[length] != '(' && at[length] != '[' && at[length] != ' ') length++;
    add_name(at, length, SIZE_MAX);
  }
  (void)fclose(file);
}

void lint_natives_collect(const Lint *lint, const char *path) {
  if (lint_text_starts_with(path, "src/third_party/")) return;
  if (lint_text_starts_with(path, "src/") && lint_text_ends_with(path, ".h")) collect_header(lint, path);
  if (lint_text_starts_with(path, "src/stdlib/") && lint_text_ends_with(path, ".ms")) collect_externs(lint, path);
}

/* Marks every header reachable from `from` in `seen`. */
static void reach(size_t from, bool *seen) {
  if (seen[from]) return;
  seen[from] = true;
  for (size_t at = 0; at < headers[from].include_count; at++) reach(headers[from].includes[at], seen);
}

static bool allowed(const char *name, const bool *seen) {
  if (lint_text_starts_with(name, "msrt_") || lint_text_starts_with(name, "msstd_") || lint_text_equal(name, "main"))
    return true;
  for (size_t at = 0; at < name_count; at++)
    if (lint_text_equal(names[at].text, name) && (names[at].header == SIZE_MAX || seen[names[at].header])) return true;
  return false;
}

/* True when the declaration that starts on `line` is a definition: a `{` comes before any `;`. Reads the signature's
 * further lines from `file`, counting them in `number`. */
static bool defines(FILE *file, char *line, size_t *number) {
  for (;;) {
    for (const char *at = line; *at != '\0'; at++)
      if (*at == '{' || *at == ';') return *at == '{';
    if (fgets(line, LINE_LENGTH, file) == NULL) return false;
    (*number)++;
    lint_text_chomp(line);
  }
}

void lint_natives_check(Lint *lint, const char *path) {
  if (!lint_text_starts_with(path, "src/runtime/") || !lint_text_ends_with(path, ".c")) return;
  /* The glibc floor shims define C library symbols (stat, atexit, ...) and the entry their assembly calls; the malloc
   * override defines the C library's allocator the same way. */
  if (lint_text_starts_with(path, "src/runtime/sys/glibc_") || lint_text_starts_with(path, "src/runtime/sys/malloc_"))
    return;
  FILE *file = open_in(lint, path);
  if (file == NULL) return;
  bool *seen = calloc(header_count + 1, sizeof *seen);
  if (seen == NULL) abort();
  char line[LINE_LENGTH], target[LINT_PATH_LENGTH], name[NAME_LENGTH];
  First first;
  size_t number = 0;
  while (fgets(line, sizeof line, file) != NULL) {
    number++;
    lint_text_chomp(line);
    if (include_target(line, target, sizeof target)) {
      for (size_t at = 0; at < header_count; at++)
        if (lint_text_equal(headers[at].path, target)) reach(at, seen);
      continue;
    }
    if (!declared_name(line, &first) || first.is_static) continue;
    (void)snprintf(name, sizeof name, "%.*s", (int)first.length, first.start);
    const size_t at = number;
    if (!defines(file, line, &number) || allowed(name, seen)) continue;
    char message[256];
    (void)snprintf(message, sizeof message,
                   "%s is not static, not a program entry (msrt_*, msstd_*, an extern fn) and not declared in a "
                   "header this file includes",
                   name);
    lint_report(lint, path, at, "native-entry", message);
  }
  (void)fclose(file);
  free(seen);
}
