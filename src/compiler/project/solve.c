/* Owns dependency resolution: collecting requirements, picking the highest tag per compatible bucket (or commit
 * per pin), downloading into the cache, and building the resolved copy graph. */
#include "compiler/project/project_internal.h"

#include "base/message.h"
#include "base/sort.h"

/* The most rounds before the resolver gives up on a graph whose picks keep changing. */
enum { kMaxRounds = 64 };

typedef struct Ask {
  MsSpan asker; /* `the project` or a copy's id */
  MsSpan alias;
  const MsDependency *dep;
  MsSpan repo;
  bool nested;
} Ask;

typedef struct Group {
  MsSpan repo;
  bool has_bucket;
  MsBucket bucket;
} Group;

typedef struct Choice {
  Group group;
  MsSpan url;
  MsSpan reference;
} Choice;

typedef struct Download {
  MsSpan url;
  MsSpan reference;
  MsFetched fetched;
} Download;

typedef struct VersionTag {
  MsVersion version;
  MsSpan tag;
} VersionTag;

typedef struct TagSet {
  MsSpan repo;
  VersionTag *tags;
  size_t count;
} TagSet;

MS_LIST_DEFINE(AskList, ask_list, Ask)
MS_LIST_DEFINE(ChoiceList, choice_list, Choice)
MS_LIST_DEFINE(DownloadList, download_list, Download)
MS_LIST_DEFINE(TagSetList, tag_set_list, TagSet)
MS_LIST_DEFINE(AskPointerList, ask_pointer_list, const Ask *)

typedef struct Solver {
  MsArena *arena;
  const MsResolveRequest *request;
  AskList asks;
  ChoiceList chosen;
  DownloadList downloads;
  TagSetList tags;
  MsSpan *error;
} Solver;

static bool solver_fail(Solver *s, MsSpan message) {
  *s->error = message;
  return false;
}

static bool group_equal(const Group *a, const Group *b) {
  return ms_span_equal(a->repo, b->repo) && a->has_bucket == b->has_bucket &&
         (!a->has_bucket || ms_bucket_equal(a->bucket, b->bucket));
}

static MsSpan choice_id(Solver *s, const Choice *choice) {
  return ms_lock_copy_id(s->arena, choice->url, choice->reference);
}

static const Download *find_download(const Solver *s, MsSpan url, MsSpan reference) {
  for (size_t i = 0; i < s->downloads.len; i++) {
    const Download *d = &s->downloads.ptr[i];
    if (ms_span_equal(d->url, url) && ms_span_equal(d->reference, reference)) {
      return d;
    }
  }
  return NULL;
}

MsSpan ms_dependency_describe(MsArena *arena, const MsDependency *dependency) {
  if (dependency->kind != MS_SOURCE_VERSION) {
    return dependency->reference;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_requirement_append(&text, &dependency->requirement);
  return ms_message_take_builder(arena, &text);
}

/* A requirement that names the release before `v`, as a hint in an error. */
static MsSpan earlier(MsArena *arena, const MsVersion *v) {
  MsStrBuild text = ms_strbuild_new();
  if (v->patch > 0) {
    ms_strbuild_printf(&text, "%llu.%llu.%llu", (unsigned long long)v->major, (unsigned long long)v->minor,
                       (unsigned long long)(v->patch - 1));
  } else if (v->minor > 0) {
    ms_strbuild_printf(&text, "%llu.%llu", (unsigned long long)v->major, (unsigned long long)(v->minor - 1));
  } else {
    ms_strbuild_printf(&text, "%llu", (unsigned long long)(v->major > 0 ? v->major - 1 : 0));
  }
  return ms_message_take_builder(arena, &text);
}

static MsSpan version_text(MsArena *arena, const MsVersion *version) {
  MsStrBuild text = ms_strbuild_new();
  ms_version_append(&text, version);
  return ms_message_take_builder(arena, &text);
}

bool ms_resolve_check_version(MsArena *arena, const char *what, MsSpan url, MsSpan reference,
                              const MsManifest *manifest, MsSpan *error) {
  MsVersion tagged = {0};
  if (!ms_version_of_tag(arena, reference, &tagged) || !manifest->has_version ||
      ms_version_compare(&tagged, &manifest->version) == 0) {
    return true;
  }
  *error = ms_message_format(arena,
                             "%s tag %S of %S holds ms.toml version %S, not %S; ask the author to fix the tag, or "
                             "require an earlier version such as =%S",
                             what, reference, url, version_text(arena, &manifest->version),
                             version_text(arena, &tagged), earlier(arena, &tagged));
  return false;
}

/* ---- picking tags, downloads & pins ---- */

static bool satisfies(const MsDependency *dep, const MsVersion *version) {
  return version != NULL && dep->kind == MS_SOURCE_VERSION && ms_requirement_matches(&dep->requirement, version);
}

static bool tag_satisfies(Solver *s, const AskPointerList *members, MsSpan tag) {
  MsVersion version = {0};
  if (!ms_version_of_tag(s->arena, tag, &version)) {
    return false;
  }
  for (size_t i = 0; i < members->len; i++) {
    if (!satisfies(members->ptr[i]->dep, &version)) {
      return false;
    }
  }
  return true;
}

static int64_t compare_version_tags(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const VersionTag *x = (const VersionTag *)(const void *)a;
  const VersionTag *y = (const VersionTag *)(const void *)b;
  const int by_version = ms_version_compare(&x->version, &y->version);
  return by_version != 0 ? by_version : ms_span_compare(x->tag, y->tag);
}

static bool add_tag(Solver *s, MsSpan url, MsSpan tag, VersionTag *found, size_t *count) {
  VersionTag entry = {.tag = tag};
  if (!ms_version_of_tag(s->arena, tag, &entry.version)) {
    return true;
  }
  for (size_t i = 0; i < *count; i++) {
    if (ms_version_compare(&found[i].version, &entry.version) == 0) {
      return solver_fail(s, ms_message_format(s->arena, "%S has both %S and %S for version %S; delete one of the tags",
                                              url, found[i].tag, tag, version_text(s->arena, &entry.version)));
    }
  }
  found[(*count)++] = entry;
  return true;
}

static const TagSet *tags_of(Solver *s, MsSpan url) {
  const MsSpan repo = ms_lock_repo_key(s->arena, url);
  for (size_t i = 0; i < s->tags.len; i++) {
    if (ms_span_equal(s->tags.ptr[i].repo, repo)) {
      return &s->tags.ptr[i];
    }
  }
  MsSpan *names = NULL;
  size_t n = 0;
  if (!s->request->remote->tags(s->request->remote->self, s->arena, url, &names, &n, s->error)) {
    return NULL;
  }
  TagSet set = {.repo = repo, .tags = MS_ARENA_NEW_ARRAY(s->arena, VersionTag, n + 1)};
  for (size_t i = 0; i < n; i++) {
    if (!add_tag(s, url, names[i], set.tags, &set.count)) {
      return NULL;
    }
  }
  ms_sort((uint8_t *)set.tags, set.count, sizeof(VersionTag), compare_version_tags, NULL);
  tag_set_list_push(&s->tags, set);
  return &s->tags.ptr[s->tags.len - 1];
}

static MsSpan joined(Solver *s, const MsSpan *parts, size_t count, const char *separator) {
  MsStrBuild text = ms_strbuild_new();
  for (size_t i = 0; i < count; i++) {
    if (i > 0) {
      ms_strbuild_append_text(&text, separator);
    }
    ms_strbuild_append(&text, parts[i]);
  }
  return ms_message_take_builder(s->arena, &text);
}

static bool fail_no_tag(Solver *s, MsSpan repo, const AskPointerList *members, const TagSet *listed, MsBucket bucket) {
  MsSpan *asked = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, members->len + 1);
  bool by_one = false;
  for (size_t i = 0; i < members->len; i++) {
    const Ask *ask = members->ptr[i];
    asked[i] = ms_message_format(s->arena, "%S asks %S", ask->asker, ms_dependency_describe(s->arena, ask->dep));
    for (size_t j = 0; j < listed->count; j++) {
      const VersionTag *entry = &listed->tags[j];
      const MsBucket own = ms_version_bucket(&entry->version);
      by_one = by_one || (ms_bucket_equal(own, bucket) && satisfies(ask->dep, &entry->version));
    }
  }
  MsSpan *available = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, listed->count + 1);
  for (size_t i = 0; i < listed->count; i++) {
    available[i] = version_text(s->arena, &listed->tags[i].version);
  }
  const MsSpan asked_text = joined(s, asked, members->len, " and ");
  if (members->len > 1 && by_one) {
    return solver_fail(s, ms_message_format(s->arena, "%S: %S; no tag satisfies all of them (tags: %S)", repo,
                                            asked_text, joined(s, available, listed->count, ", ")));
  }
  const MsSpan names = listed->count == 0 ? ms_span_of_text("none") : joined(s, available, listed->count, ", ");
  return solver_fail(s, ms_message_format(s->arena, "no tag of %S satisfies %S (tags: %S)", repo, asked_text, names));
}

static bool best(Solver *s, MsSpan repo, MsBucket bucket, const AskPointerList *members, const TagSet *listed,
                 MsSpan *tag) {
  for (size_t i = listed->count; i > 0; i--) {
    const VersionTag *entry = &listed->tags[i - 1];
    if (!ms_bucket_equal(ms_version_bucket(&entry->version), bucket)) {
      continue;
    }
    bool all = true;
    for (size_t j = 0; j < members->len; j++) {
      all = all && satisfies(members->ptr[j]->dep, &entry->version);
    }
    if (all) {
      *tag = entry->tag;
      return true;
    }
  }
  return fail_no_tag(s, repo, members, listed, bucket);
}

static const MsLockEntry *locked_for(const Solver *s, MsSpan url, MsSpan reference) {
  const MsSpan spec = ms_message_format(s->arena, "%S#%S", url, reference);
  for (size_t i = 0; i < s->request->nold; i++) {
    if (ms_span_equal(s->request->old[i].spec, spec)) {
      return &s->request->old[i];
    }
  }
  return NULL;
}

static bool download(Solver *s, MsSpan url, MsSpan reference, const MsLockEntry *locked, bool nested) {
  Download entry = {.url = url, .reference = reference};
  if (!s->request->remote->fetch(s->request->remote->self, s->arena, url, reference, locked, nested, &entry.fetched,
                                 s->error) ||
      !ms_resolve_check_version(s->arena, "package", url, reference, entry.fetched.manifest, s->error)) {
    return false;
  }
  download_list_push(&s->downloads, entry);
  return true;
}

static bool nested_ask_of(const Solver *s, MsSpan repo) {
  for (size_t i = 0; i < s->asks.len; i++) {
    if (s->asks.ptr[i].nested && ms_span_equal(ms_lock_repo_key(s->arena, s->asks.ptr[i].dep->url), repo)) {
      return true;
    }
  }
  return false;
}

static bool download_choices(Solver *s, const ChoiceList *next) {
  for (size_t i = 0; i < next->len; i++) {
    const Choice *choice = &next->ptr[i];
    if (find_download(s, choice->url, choice->reference) != NULL) {
      continue;
    }
    const MsLockEntry *locked = locked_for(s, choice->url, choice->reference);
    const bool nested = nested_ask_of(s, ms_lock_repo_key(s->arena, choice->url));
    if (!download(s, choice->url, choice->reference, locked, nested)) {
      return false;
    }
  }
  return true;
}

static bool better_name(MsSpan current, MsSpan candidate) {
  const bool a = ms_package_is_hex(current, 40);
  const bool b = ms_package_is_hex(candidate, 40);
  return a != b ? a : ms_span_compare(candidate, current) > 0;
}

static const MsLockEntry *locked_pin(const Solver *s, const Ask *ask) {
  return ms_project_span_in(s->request->update, s->request->nupdate, ask->alias)
             ? NULL
             : locked_for(s, ask->dep->url, ask->dep->reference);
}

static bool pin_conflict(Solver *s, MsSpan repo, const Ask *first, const Ask *ask) {
  return solver_fail(s, ms_message_format(s->arena, "%S is pinned to %S by %S and to %S by %S, which are different "
                                                    "commits; pin one",
                                          repo, ms_dependency_describe(s->arena, first->dep), first->asker,
                                          ms_dependency_describe(s->arena, ask->dep), ask->asker));
}

static bool pick_pin(Solver *s, MsSpan repo, const AskPointerList *pins, Choice *out) {
  const Ask *by = NULL;
  MsSpan commit = {0};
  for (size_t i = 0; i < pins->len; i++) {
    const Ask *ask = pins->ptr[i];
    const MsSpan reference = ask->dep->reference;
    if (find_download(s, ask->dep->url, reference) == NULL &&
        !download(s, ask->dep->url, reference, locked_pin(s, ask), ask->nested)) {
      return false;
    }
    const MsSpan found = find_download(s, ask->dep->url, reference)->fetched.entry.revision;
    if (by == NULL) {
      *out = (Choice){.group = {.repo = repo}, .url = ask->dep->url, .reference = reference};
      by = ask;
      commit = found;
      continue;
    }
    if (!ms_span_equal(commit, found)) {
      return pin_conflict(s, repo, by, ask);
    }
    if (better_name(out->reference, reference)) {
      *out = (Choice){.group = {.repo = repo}, .url = ask->dep->url, .reference = reference};
      by = ask;
    }
  }
  return true;
}

static bool has_nested_non_https(Solver *s, const AskPointerList *list) {
  for (size_t i = 0; i < list->len; i++) {
    const Ask *ask = list->ptr[i];
    if (ask->nested && !ms_span_starts_with_text(ask->dep->url, "https://")) {
      return solver_fail(s, ms_message_format(s->arena,
                                              "%S depends on %S = %S; a package's own dependencies must use "
                                              "https:// URLs, because file:// reads the machine running ms install",
                                              ask->asker, ask->alias, ask->dep->url));
    }
  }
  return false;
}

static bool locked_tag(Solver *s, MsSpan repo, MsBucket bucket, const AskPointerList *members, MsSpan *tag) {
  const MsSpan prefix = ms_message_format(s->arena, "%S@", repo);
  for (size_t i = 0; i < s->request->nold; i++) {
    const MsLockEntry *entry = &s->request->old[i];
    MsSpan id = {0}, url = {0}, candidate = {0};
    MsVersion version = {0};
    if (!ms_lock_id_of_spec(s->arena, entry->spec, &id) || !ms_span_starts_with(id, prefix) ||
        !ms_lock_entry_version(s->arena, entry, &version) || !ms_bucket_equal(ms_version_bucket(&version), bucket) ||
        !ms_project_split_spec(entry->spec, &url, &candidate)) {
      continue;
    }
    if (tag_satisfies(s, members, candidate)) {
      *tag = candidate;
      return true;
    }
  }
  return false;
}

static bool pick_bucket(Solver *s, MsSpan repo, MsBucket bucket, const AskPointerList *wants, ChoiceList *next) {
  AskPointerList members = {0};
  bool updating = false;
  for (size_t i = 0; i < wants->len; i++) {
    if (ms_bucket_equal(ms_requirement_bucket(&wants->ptr[i]->dep->requirement), bucket)) {
      ask_pointer_list_push(&members, wants->ptr[i]);
      updating = updating || ms_project_span_in(s->request->update, s->request->nupdate, wants->ptr[i]->alias);
    }
  }
  const MsSpan url = wants->ptr[0]->dep->url;
  MsSpan reference = {0};
  bool ok = true;
  if (updating || !locked_tag(s, repo, bucket, &members, &reference)) {
    const TagSet *listed = tags_of(s, url);
    ok = listed != NULL && best(s, repo, bucket, &members, listed, &reference);
  }
  if (ok) {
    choice_list_push(next, (Choice){.group = {.repo = repo, .has_bucket = true, .bucket = bucket}, .url = url,
                                    .reference = reference});
  }
  ask_pointer_list_free(&members);
  return ok;
}

static bool pick_buckets(Solver *s, MsSpan repo, const AskPointerList *wants, ChoiceList *next) {
  MsBucket seen[64];
  size_t count = 0;
  for (size_t i = 0; i < wants->len; i++) {
    const MsBucket bucket = ms_requirement_bucket(&wants->ptr[i]->dep->requirement);
    bool known = false;
    for (size_t j = 0; j < count; j++) {
      known = known || ms_bucket_equal(seen[j], bucket);
    }
    if (!known && count < 64) {
      seen[count++] = bucket;
    }
  }
  for (size_t i = 1; i < count; i++) {
    for (size_t j = i; j > 0 && (seen[j].kind < seen[j - 1].kind ||
                                 (seen[j].kind == seen[j - 1].kind && seen[j].number < seen[j - 1].number));
         j--) {
      const MsBucket swap = seen[j];
      seen[j] = seen[j - 1];
      seen[j - 1] = swap;
    }
  }
  for (size_t i = 0; i < count; i++) {
    if (!pick_bucket(s, repo, seen[i], wants, next)) {
      return false;
    }
  }
  return true;
}

static bool pick_repo(Solver *s, MsSpan repo, const AskPointerList *list, ChoiceList *next) {
  if (has_nested_non_https(s, list)) {
    return false;
  }
  AskPointerList pins = {0};
  AskPointerList wants = {0};
  for (size_t i = 0; i < list->len; i++) {
    ask_pointer_list_push(list->ptr[i]->dep->kind == MS_SOURCE_VERSION ? &wants : &pins, list->ptr[i]);
  }
  bool ok = true;
  if (pins.len > 0 && wants.len > 0) {
    ok = solver_fail(s, ms_message_format(s->arena,
                                          "%S is needed at %S by %S and at %S by %S; use one kind of dependency for "
                                          "a repository, either pinned with tag or sha or by version",
                                          repo, ms_dependency_describe(s->arena, pins.ptr[0]->dep),
                                          pins.ptr[0]->asker, ms_dependency_describe(s->arena, wants.ptr[0]->dep),
                                          wants.ptr[0]->asker));
  } else if (pins.len > 0) {
    Choice pinned = {0};
    ok = pick_pin(s, repo, &pins, &pinned);
    if (ok) {
      choice_list_push(next, pinned);
    }
  } else {
    ok = pick_buckets(s, repo, &wants, next);
  }
  ask_pointer_list_free(&pins);
  ask_pointer_list_free(&wants);
  return ok;
}

static bool solver_choose(Solver *s, ChoiceList *next) {
  MsSpan *repos = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, s->asks.len + 1);
  size_t count = 0;
  for (size_t i = 0; i < s->asks.len; i++) {
    if (!ms_project_span_in(repos, count, s->asks.ptr[i].repo)) {
      repos[count++] = s->asks.ptr[i].repo;
    }
  }
  ms_sort((uint8_t *)repos, count, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  for (size_t r = 0; r < count; r++) {
    AskPointerList list = {0};
    for (size_t i = 0; i < s->asks.len; i++) {
      if (ms_span_equal(s->asks.ptr[i].repo, repos[r])) {
        ask_pointer_list_push(&list, &s->asks.ptr[i]);
      }
    }
    const bool ok = pick_repo(s, repos[r], &list, next);
    ask_pointer_list_free(&list);
    if (!ok) {
      return false;
    }
  }
  return download_choices(s, next);
}

/* ---- collecting & rounds ---- */

static void add_asks(Solver *s, MsSpan asker, const MsManifest *manifest, bool nested) {
  for (size_t i = 0; i < manifest->dependencies.len; i++) {
    const MsDependency *dep = &manifest->dependencies.ptr[i];
    ask_list_push(&s->asks, (Ask){.asker = asker, .alias = dep->name, .dep = dep,
                                  .repo = ms_lock_repo_key(s->arena, dep->url), .nested = nested});
  }
}

static int64_t compare_asks(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Ask *x = (const Ask *)(const void *)a;
  const Ask *y = (const Ask *)(const void *)b;
  const int by_asker = ms_span_compare(x->asker, y->asker);
  return by_asker != 0 ? by_asker : ms_span_compare(x->alias, y->alias);
}

static void collect(Solver *s) {
  ask_list_free(&s->asks);
  for (size_t i = 0; i < s->request->nroots; i++) {
    add_asks(s, s->request->roots[i].name, s->request->roots[i].manifest, false);
  }
  for (size_t i = 0; i < s->chosen.len; i++) {
    const Choice *choice = &s->chosen.ptr[i];
    bool seen = false;
    for (size_t j = 0; j < i; j++) {
      seen = seen || (ms_span_equal(s->chosen.ptr[j].url, choice->url) &&
                      ms_span_equal(s->chosen.ptr[j].reference, choice->reference));
    }
    const Download *download = seen ? NULL : find_download(s, choice->url, choice->reference);
    if (download != NULL) {
      add_asks(s, choice_id(s, choice), download->fetched.manifest, true);
    }
  }
  ms_sort((uint8_t *)s->asks.ptr, s->asks.len, sizeof(Ask), compare_asks, NULL);
}

static bool choices_equal(const ChoiceList *a, const ChoiceList *b) {
  if (a->len != b->len) {
    return false;
  }
  for (size_t i = 0; i < a->len; i++) {
    if (!group_equal(&a->ptr[i].group, &b->ptr[i].group) || !ms_span_equal(a->ptr[i].url, b->ptr[i].url) ||
        !ms_span_equal(a->ptr[i].reference, b->ptr[i].reference)) {
      return false;
    }
  }
  return true;
}

static int64_t compare_copies(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const MsCopy *)(const void *)a)->id, ((const MsCopy *)(const void *)b)->id);
}

static int64_t compare_names(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return ms_span_compare(((const MsRootName *)(const void *)a)->alias, ((const MsRootName *)(const void *)b)->alias);
}

static const Choice *choice_of(const Solver *s, const Ask *ask) {
  Group group = {.repo = ask->repo};
  if (ask->dep->kind == MS_SOURCE_VERSION) {
    group.has_bucket = true;
    group.bucket = ms_requirement_bucket(&ask->dep->requirement);
  }
  for (size_t i = 0; i < s->chosen.len; i++) {
    if (group_equal(&s->chosen.ptr[i].group, &group)) {
      return &s->chosen.ptr[i];
    }
  }
  return NULL;
}

static void add_copy(Solver *s, MsResolved *out, size_t *count, const Choice *choice) {
  const Download *download = find_download(s, choice->url, choice->reference);
  if (download == NULL) {
    return;
  }
  MsCopy copy = {.id = choice_id(s, choice), .url = choice->url, .reference = choice->reference,
                 .entry = download->fetched.entry, .manifest = download->fetched.manifest};
  copy.entry.id = copy.id;
  copy.entry.spec = ms_message_format(s->arena, "%S#%S", choice->url, choice->reference);
  for (size_t i = 0; i < *count; i++) {
    if (ms_span_equal(out->copies[i].id, copy.id)) {
      out->copies[i] = copy;
      return;
    }
  }
  out->copies[(*count)++] = copy;
}

static bool is_root(const Solver *s, MsSpan asker) {
  for (size_t i = 0; i < s->request->nroots; i++) {
    if (ms_span_equal(s->request->roots[i].name, asker)) {
      return true;
    }
  }
  return false;
}

static bool add_names(Solver *s, MsResolved *out) {
  out->roots = MS_ARENA_NEW_ARRAY(s->arena, MsRootName, s->asks.len + 1);
  for (size_t i = 0; i < s->asks.len; i++) {
    const Ask *ask = &s->asks.ptr[i];
    if (!is_root(s, ask->asker)) {
      continue;
    }
    const Choice *choice = choice_of(s, ask);
    if (choice == NULL) {
      return solver_fail(s, ms_message_format(s->arena, "%S was not resolved", ask->alias));
    }
    const MsRootName name = {.alias = ask->alias, .id = choice_id(s, choice)};
    bool replaced = false;
    for (size_t j = 0; j < out->nroots; j++) {
      if (ms_span_equal(out->roots[j].alias, name.alias)) {
        out->roots[j] = name;
        replaced = true;
      }
    }
    if (!replaced) {
      out->roots[out->nroots++] = name;
    }
  }
  ms_sort((uint8_t *)out->roots, out->nroots, sizeof(MsRootName), compare_names, NULL);
  return true;
}

static bool finish(Solver *s, MsResolved *out) {
  out->copies = MS_ARENA_NEW_ARRAY(s->arena, MsCopy, s->chosen.len + 1);
  for (size_t i = 0; i < s->chosen.len; i++) {
    add_copy(s, out, &out->ncopies, &s->chosen.ptr[i]);
  }
  ms_sort((uint8_t *)out->copies, out->ncopies, sizeof(MsCopy), compare_copies, NULL);
  return add_names(s, out);
}

static MsSpan unmatched_update(const Solver *s) {
  for (size_t i = 0; i < s->request->nupdate; i++) {
    bool matched = false;
    for (size_t j = 0; j < s->asks.len; j++) {
      matched = matched || ms_span_equal(s->asks.ptr[j].alias, s->request->update[i]);
    }
    if (!matched) {
      return s->request->update[i];
    }
  }
  return (MsSpan){0};
}

static bool run_rounds(Solver *s, MsResolved *out) {
  for (size_t round = 0; round < kMaxRounds; round++) {
    collect(s);
    ChoiceList next = {0};
    if (!solver_choose(s, &next)) {
      choice_list_free(&next);
      return false;
    }
    if (choices_equal(&next, &s->chosen)) {
      choice_list_free(&next);
      const MsSpan missing = unmatched_update(s);
      return missing.len != 0 ? solver_fail(s, ms_message_format(s->arena, "--update %S: no such dependency", missing))
                              : finish(s, out);
    }
    choice_list_free(&s->chosen);
    s->chosen = next;
  }
  const MsSpan moving = s->chosen.len > 0 ? s->chosen.ptr[0].group.repo : ms_span_of_text("a repository");
  return solver_fail(s, ms_message_format(s->arena,
                                          "dependencies do not settle after %u rounds; the picks for %S keep "
                                          "changing, so pin one version with tag or sha",
                                          (unsigned)kMaxRounds, moving));
}

bool ms_resolve(MsArena *arena, const MsResolveRequest *request, MsResolved *out, MsSpan *error) {
  Solver solver = {.arena = arena, .request = request, .error = error};
  *out = (MsResolved){0};
  const bool ok = run_rounds(&solver, out);
  ask_list_free(&solver.asks);
  choice_list_free(&solver.chosen);
  download_list_free(&solver.downloads);
  tag_set_list_free(&solver.tags);
  return ok;
}
