/* compiler/project/solve.c: dependency solver, effect checks, and package graph wiring. */
#include "compiler/project/project_internal.h"

#include "base/file.h"
#include "base/sha256.h"
#include "base/sort.h"

enum { kMaxRounds = 64, kMaxDepth = 8 };

typedef struct Ask {
  MsSpan asker, alias, repo;
  const MsDependency *dep;
  bool nested;
} Ask;

typedef struct Group {
  MsSpan repo;
  bool has_bucket;
  MsBucket bucket;
} Group;

typedef struct Choice {
  Group group;
  MsSpan url, reference;
} Choice;

typedef struct Download {
  MsSpan url, reference;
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

typedef struct Solver {
  MsArena *arena;
  const MsResolveRequest *request;
  AskList asks;
  ChoiceList chosen;
  DownloadList downloads;
  TagSetList tags;
  MsSpan *error;
} Solver;

static bool group_equal(const Group *a, const Group *b) {
  return ms_span_equal(a->repo, b->repo) && a->has_bucket == b->has_bucket &&
         (!a->has_bucket || ms_bucket_equal(a->bucket, b->bucket));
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

static MsSpan dependency_describe(MsArena *arena, const MsDependency *dependency) {
  if (dependency->kind != MS_SOURCE_VERSION) {
    return dependency->reference;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_requirement_append(&text, &dependency->requirement);
  return ms_message_take_builder(arena, &text);
}

static MsSpan version_text(MsArena *arena, const MsVersion *version) {
  MsStrBuild text = ms_strbuild_new();
  ms_version_append(&text, version);
  return ms_message_take_builder(arena, &text);
}

static bool check_version(MsArena *arena, const char *what, MsSpan url, MsSpan reference,
                          const MsManifest *manifest, MsSpan *error) {
  MsVersion tagged = {0};
  if (!ms_version_of_tag(arena, reference, &tagged) || !manifest->has_version ||
      ms_version_compare(&tagged, &manifest->version) == 0) {
    return true;
  }
  const MsSpan hint = tagged.patch > 0 ? ms_message_format(arena, "%z.%z.%z", (size_t)tagged.major, (size_t)tagged.minor, (size_t)(tagged.patch - 1))
                    : tagged.minor > 0 ? ms_message_format(arena, "%z.%z", (size_t)tagged.major, (size_t)(tagged.minor - 1))
                                       : ms_message_format(arena, "%z", (size_t)(tagged.major > 0 ? tagged.major - 1 : 0));
  return ms_project_fail_spanf(arena, error,
                               "%s tag %S of %S holds ms.toml version %S, not %S; ask the author to fix the tag, or "
                               "require an earlier version such as =%S",
                               what, reference, url, version_text(arena, &manifest->version),
                               version_text(arena, &tagged), hint);
}

static int64_t compare_version_tags(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const VersionTag *x = (const VersionTag *)(const void *)a, *y = (const VersionTag *)(const void *)b;
  const int by_version = ms_version_compare(&x->version, &y->version);
  return by_version != 0 ? by_version : ms_span_compare(x->tag, y->tag);
}

static const TagSet *tags_of(Solver *s, MsSpan url) {
  const MsSpan repo = ms_lock_repo_key(s->arena, url);
  const TagSet *cached = ms_project_find_key(s->tags.ptr, s->tags.len, sizeof(TagSet), repo);
  if (cached != NULL) {
    return cached;
  }
  MsSpan *names = NULL;
  size_t n = 0;
  if (!s->request->remote->tags(s->request->remote->self, s->arena, url, &names, &n, s->error)) {
    return NULL;
  }
  TagSet set = {.repo = repo, .tags = MS_ARENA_NEW_ARRAY(s->arena, VersionTag, n + 1)};
  for (size_t i = 0; i < n; i++) {
    VersionTag entry = {.tag = names[i]};
    if (!ms_version_of_tag(s->arena, names[i], &entry.version)) {
      continue;
    }
    for (size_t j = 0; j < set.count; j++) {
      if (ms_version_compare(&set.tags[j].version, &entry.version) == 0) {
        (void)ms_project_fail_spanf(s->arena, s->error,
                                    "%S has both %S and %S for version %S; delete one of the tags",
                                    url, set.tags[j].tag, names[i], version_text(s->arena, &entry.version));
        return NULL;
      }
    }
    set.tags[set.count++] = entry;
  }
  ms_sort((uint8_t *)set.tags, set.count, sizeof(VersionTag), compare_version_tags, NULL);
  tag_set_list_push(&s->tags, set);
  return &s->tags.ptr[s->tags.len - 1];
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
      !check_version(s->arena, "package", url, reference, entry.fetched.manifest, s->error)) {
    return false;
  }
  download_list_push(&s->downloads, entry);
  return true;
}

static bool pick_pin(Solver *s, MsSpan repo, const Ask *const *pins, size_t npins, Choice *out) {
  const Ask *by = NULL;
  MsSpan commit = {0};
  for (size_t i = 0; i < npins; i++) {
    const Ask *ask = pins[i];
    const MsSpan reference = ask->dep->reference;
    if (find_download(s, ask->dep->url, reference) == NULL) {
      const MsLockEntry *locked = ms_project_span_in(s->request->update, s->request->nupdate, ask->alias)
                                      ? NULL
                                      : locked_for(s, ask->dep->url, reference);
      if (!download(s, ask->dep->url, reference, locked, ask->nested)) {
        return false;
      }
    }
    const MsSpan found = find_download(s, ask->dep->url, reference)->fetched.entry.revision;
    if (by == NULL) {
      *out = (Choice){.group = {.repo = repo}, .url = ask->dep->url, .reference = reference};
      by = ask;
      commit = found;
      continue;
    }
    if (!ms_span_equal(commit, found)) {
      return ms_project_fail_spanf(s->arena, s->error,
                                   "%S is pinned to %S by %S and to %S by %S, which are different commits; pin one",
                                   repo, dependency_describe(s->arena, by->dep), by->asker,
                                   dependency_describe(s->arena, ask->dep), ask->asker);
    }
    const bool a = ms_package_is_hex(out->reference, 40), b = ms_package_is_hex(reference, 40);
    if (a != b ? a : ms_span_compare(reference, out->reference) > 0) {
      *out = (Choice){.group = {.repo = repo}, .url = ask->dep->url, .reference = reference};
      by = ask;
    }
  }
  return true;
}

static bool all_satisfy(const Ask *const *members, size_t n, const MsVersion *v) {
  for (size_t i = 0; i < n; i++) {
    if (!ms_requirement_matches(&members[i]->dep->requirement, v)) {
      return false;
    }
  }
  return true;
}

static bool pick_bucket(Solver *s, MsSpan repo, MsBucket bucket, const Ask *const *wants, size_t nwants, ChoiceList *next) {
  const Ask **members = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, nwants);
  size_t n = 0;
  bool updating = false;
  for (size_t i = 0; i < nwants; i++) {
    if (ms_bucket_equal(ms_version_bucket(&wants[i]->dep->requirement.ver), bucket)) {
      members[n++] = wants[i];
      updating = updating || ms_project_span_in(s->request->update, s->request->nupdate, wants[i]->alias);
    }
  }
  const MsSpan url = wants[0]->dep->url, prefix = ms_message_format(s->arena, "%S@", repo);
  MsSpan reference = {0};
  bool hit = false;
  for (size_t i = 0; !updating && i < s->request->nold; i++) {
    MsVersion ver = {0};
    if (ms_lock_entry_in_bucket(s->arena, &s->request->old[i], prefix, bucket, true, &reference, &ver) &&
        all_satisfy(members, n, &ver)) {
      hit = true;
      break;
    }
  }
  if (!hit) {
    const TagSet *listed = tags_of(s, url);
    if (listed == NULL) {
      return false;
    }
    for (size_t i = listed->count; i > 0; i--) {
      const VersionTag *entry = &listed->tags[i - 1];
      if (ms_bucket_equal(ms_version_bucket(&entry->version), bucket) && all_satisfy(members, n, &entry->version)) {
        reference = entry->tag;
        hit = true;
        break;
      }
    }
    if (!hit) {
      MsSpan *asked = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, n + 1);
      bool by_one = false;
      for (size_t i = 0; i < n; i++) {
        asked[i] = ms_message_format(s->arena, "%S asks %S", members[i]->asker,
                                     dependency_describe(s->arena, members[i]->dep));
        for (size_t j = 0; j < listed->count; j++) {
          const VersionTag *e = &listed->tags[j];
          by_one = by_one || (ms_bucket_equal(ms_version_bucket(&e->version), bucket) &&
                              ms_requirement_matches(&members[i]->dep->requirement, &e->version));
        }
      }
      MsSpan *avail = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, listed->count + 1);
      for (size_t i = 0; i < listed->count; i++) {
        avail[i] = version_text(s->arena, &listed->tags[i].version);
      }
      const MsSpan asked_text = ms_project_join_spans(s->arena, asked, n, " and ", false);
      if (n > 1 && by_one) {
        return ms_project_fail_spanf(s->arena, s->error, "%S: %S; no tag satisfies all of them (tags: %S)", repo,
                                     asked_text, ms_project_join_spans(s->arena, avail, listed->count, ", ", false));
      }
      const MsSpan tnames = listed->count == 0 ? ms_span_of_text("none")
                                               : ms_project_join_spans(s->arena, avail, listed->count, ", ", false);
      return ms_project_fail_spanf(s->arena, s->error, "no tag of %S satisfies %S (tags: %S)", repo, asked_text, tnames);
    }
  }
  choice_list_push(next, (Choice){.group = {.repo = repo, .has_bucket = true, .bucket = bucket},
                                  .url = url, .reference = reference});
  return true;
}

static bool pick_repo(Solver *s, MsSpan repo, const Ask *const *list, size_t nlist, ChoiceList *next) {
  for (size_t i = 0; i < nlist; i++) {
    if (list[i]->nested && !ms_span_starts_with_text(list[i]->dep->url, "https://")) {
      return ms_project_fail_spanf(s->arena, s->error,
                                   "%S depends on %S = %S; a package's own dependencies must use "
                                   "https:// URLs, because file:// reads the machine running ms install",
                                   list[i]->asker, list[i]->alias, list[i]->dep->url);
    }
  }
  const Ask **pins = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, nlist);
  const Ask **wants = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, nlist);
  size_t npins = 0, nwants = 0;
  for (size_t i = 0; i < nlist; i++) {
    if (list[i]->dep->kind == MS_SOURCE_VERSION) {
      wants[nwants++] = list[i];
    } else {
      pins[npins++] = list[i];
    }
  }
  if (npins > 0 && nwants > 0) {
    return ms_project_fail_spanf(s->arena, s->error,
                                 "%S is needed at %S by %S and at %S by %S; use one kind of dependency for "
                                 "a repository, either pinned with tag or sha or by version",
                                 repo, dependency_describe(s->arena, pins[0]->dep), pins[0]->asker,
                                 dependency_describe(s->arena, wants[0]->dep), wants[0]->asker);
  }
  if (npins > 0) {
    Choice pinned = {0};
    if (!pick_pin(s, repo, pins, npins, &pinned)) {
      return false;
    }
    choice_list_push(next, pinned);
    return true;
  }
  MsBucket seen[64];
  size_t count = 0;
  for (size_t i = 0; i < nwants; i++) {
    const MsBucket b = ms_version_bucket(&wants[i]->dep->requirement.ver);
    size_t j = 0;
    while (j < count && !ms_bucket_equal(seen[j], b)) {
      j++;
    }
    if (j == count && count < 64) {
      seen[count++] = b;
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
    if (!pick_bucket(s, repo, seen[i], wants, nwants, next)) {
      return false;
    }
  }
  return true;
}

static int64_t compare_asks(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Ask *x = (const Ask *)(const void *)a, *y = (const Ask *)(const void *)b;
  const int by_asker = ms_span_compare(x->asker, y->asker);
  return by_asker != 0 ? by_asker : ms_span_compare(x->alias, y->alias);
}

static int64_t compare_ask_by_repo(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Ask *x = *(const Ask *const *)(const void *)a, *y = *(const Ask *const *)(const void *)b;
  const int r = ms_span_compare(x->repo, y->repo);
  return r != 0 ? r : compare_asks(NULL, (const uint8_t *)x, (const uint8_t *)y);
}

static void add_asks(Solver *s, MsSpan asker, const MsManifest *manifest, bool nested) {
  for (size_t i = 0; i < manifest->dependencies.len; i++) {
    const MsDependency *dep = &manifest->dependencies.ptr[i];
    ask_list_push(&s->asks, (Ask){.asker = asker, .alias = dep->name, .dep = dep,
                                  .repo = ms_lock_repo_key(s->arena, dep->url), .nested = nested});
  }
}

static bool solver_choose(Solver *s, ChoiceList *next) {
  const Ask **by_repo = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, s->asks.len + 1);
  for (size_t i = 0; i < s->asks.len; i++) {
    by_repo[i] = &s->asks.ptr[i];
  }
  ms_sort((uint8_t *)by_repo, s->asks.len, sizeof(const Ask *), compare_ask_by_repo, NULL);
  for (size_t start = 0; start < s->asks.len;) {
    const MsSpan repo = by_repo[start]->repo;
    size_t end = start + 1;
    while (end < s->asks.len && ms_span_equal(by_repo[end]->repo, repo)) {
      end++;
    }
    if (!pick_repo(s, repo, by_repo + start, end - start, next)) {
      return false;
    }
    start = end;
  }
  for (size_t i = 0; i < next->len; i++) {
    const Choice *c = &next->ptr[i];
    if (find_download(s, c->url, c->reference) != NULL) {
      continue;
    }
    bool nested = false;
    const MsSpan repo = ms_lock_repo_key(s->arena, c->url);
    for (size_t j = 0; j < s->asks.len && !nested; j++) {
      nested = s->asks.ptr[j].nested && ms_span_equal(s->asks.ptr[j].repo, repo);
    }
    if (!download(s, c->url, c->reference, locked_for(s, c->url, c->reference), nested)) {
      return false;
    }
  }
  return true;
}

static bool finish(Solver *s, MsResolved *out) {
  _Static_assert(offsetof(MsCopy, id) == 0 && offsetof(MsRootName, alias) == 0 && offsetof(MsRoot, name) == 0,
                 "key must be at offset 0");
  out->copies = MS_ARENA_NEW_ARRAY(s->arena, MsCopy, s->chosen.len + 1);
  for (size_t i = 0; i < s->chosen.len; i++) {
    const Choice *c = &s->chosen.ptr[i];
    const Download *dl = find_download(s, c->url, c->reference);
    if (dl == NULL) {
      continue;
    }
    MsCopy copy = {.id = ms_lock_copy_id(s->arena, c->url, c->reference), .url = c->url, .reference = c->reference,
                   .entry = dl->fetched.entry, .manifest = dl->fetched.manifest};
    copy.entry.id = copy.id;
    copy.entry.spec = ms_message_format(s->arena, "%S#%S", c->url, c->reference);
    const MsCopy *hit = ms_project_find_key(out->copies, out->ncopies, sizeof(MsCopy), copy.id);
    out->copies[hit != NULL ? (size_t)(hit - out->copies) : out->ncopies++] = copy;
  }
  ms_sort((uint8_t *)out->copies, out->ncopies, sizeof(MsCopy), ms_sort_compare_spans, NULL);
  out->roots = MS_ARENA_NEW_ARRAY(s->arena, MsRootName, s->asks.len + 1);
  for (size_t i = 0; i < s->asks.len; i++) {
    const Ask *ask = &s->asks.ptr[i];
    if (ms_project_find_key(s->request->roots, s->request->nroots, sizeof(MsRoot), ask->asker) == NULL) {
      continue;
    }
    const Group g = {.repo = ask->repo, .has_bucket = ask->dep->kind == MS_SOURCE_VERSION,
                     .bucket = ask->dep->kind == MS_SOURCE_VERSION ? ms_version_bucket(&ask->dep->requirement.ver) : (MsBucket){0}};
    const Choice *choice = NULL;
    for (size_t k = 0; k < s->chosen.len; k++) {
      if (group_equal(&s->chosen.ptr[k].group, &g)) {
        choice = &s->chosen.ptr[k];
        break;
      }
    }
    if (choice == NULL) {
      return ms_project_fail_spanf(s->arena, s->error, "%S was not resolved", ask->alias);
    }
    const MsRootName name = {.alias = ask->alias, .id = ms_lock_copy_id(s->arena, choice->url, choice->reference)};
    const MsRootName *hit = ms_project_find_key(out->roots, out->nroots, sizeof(MsRootName), name.alias);
    out->roots[hit != NULL ? (size_t)(hit - out->roots) : out->nroots++] = name;
  }
  ms_sort((uint8_t *)out->roots, out->nroots, sizeof(MsRootName), ms_sort_compare_spans, NULL);
  return true;
}

bool ms_resolve(MsArena *arena, const MsResolveRequest *request, MsResolved *out, MsSpan *error) {
  _Static_assert(offsetof(TagSet, repo) == 0, "TagSet.repo must be at offset 0");
  Solver solver = {.arena = arena, .request = request, .error = error};
  *out = (MsResolved){0};
  bool ok = false;
  for (size_t round = 0; round < kMaxRounds; round++) {
    ask_list_free(&solver.asks);
    for (size_t i = 0; i < request->nroots; i++) {
      add_asks(&solver, request->roots[i].name, request->roots[i].manifest, false);
    }
    for (size_t i = 0; i < solver.chosen.len; i++) {
      const Choice *c = &solver.chosen.ptr[i];
      bool seen = false;
      for (size_t j = 0; j < i && !seen; j++) {
        seen = ms_span_equal(solver.chosen.ptr[j].url, c->url) && ms_span_equal(solver.chosen.ptr[j].reference, c->reference);
      }
      const Download *dl = seen ? NULL : find_download(&solver, c->url, c->reference);
      if (dl != NULL) {
        add_asks(&solver, ms_lock_copy_id(arena, c->url, c->reference), dl->fetched.manifest, true);
      }
    }
    ms_sort((uint8_t *)solver.asks.ptr, solver.asks.len, sizeof(Ask), compare_asks, NULL);
    ChoiceList next = {0};
    if (!solver_choose(&solver, &next)) {
      choice_list_free(&next);
      goto done;
    }
    bool eq = next.len == solver.chosen.len;
    for (size_t i = 0; eq && i < next.len; i++) {
      eq = group_equal(&next.ptr[i].group, &solver.chosen.ptr[i].group) &&
           ms_span_equal(next.ptr[i].url, solver.chosen.ptr[i].url) &&
           ms_span_equal(next.ptr[i].reference, solver.chosen.ptr[i].reference);
    }
    if (eq) {
      choice_list_free(&next);
      for (size_t i = 0; i < request->nupdate; i++) {
        bool matched = false;
        for (size_t j = 0; j < solver.asks.len && !matched; j++) {
          matched = ms_span_equal(solver.asks.ptr[j].alias, request->update[i]);
        }
        if (!matched) {
          ok = ms_project_fail_spanf(arena, error, "--update %S: no such dependency", request->update[i]);
          goto done;
        }
      }
      ok = finish(&solver, out);
      goto done;
    }
    choice_list_free(&solver.chosen);
    solver.chosen = next;
  }
  ok = ms_project_fail_spanf(arena, error,
                             "dependencies do not settle after %u rounds; the picks for %S keep "
                             "changing, so pin one version with tag or sha",
                             (unsigned)kMaxRounds,
                             solver.chosen.len > 0 ? solver.chosen.ptr[0].group.repo : ms_span_of_text("a repository"));
done:
  ask_list_free(&solver.asks);
  choice_list_free(&solver.chosen);
  download_list_free(&solver.downloads);
  tag_set_list_free(&solver.tags);
  return ok;
}

/* ---- effect checks & package wiring ---- */

static bool pattern_covers(MsSpan allowed, MsSpan declared) {
  if (ms_span_is_text(allowed, "*") || ms_span_equal(allowed, declared)) {
    return true;
  }
  if (ms_span_ends_with_text(allowed, ".*")) {
    const MsSpan prefix = ms_span_of(allowed.ptr, allowed.len - 2);
    return ms_span_equal(declared, prefix) ||
           (ms_span_starts_with(declared, prefix) && declared.len > prefix.len && declared.ptr[prefix.len] == '.');
  }
  size_t at = 0;
  return ms_span_starts_with_text(allowed, "*.") && !ms_span_find(declared, ms_span_of_text("*"), &at) &&
         ms_span_ends_with(declared, ms_span_of(allowed.ptr + 1, allowed.len - 1));
}

static bool effects_uncovered(const MsSpan *allowed, size_t nallowed, const MsSpan *declared, size_t ndeclared,
                              MsSpan *missing) {
  for (size_t i = 0; i < ndeclared; i++) {
    bool covered = false;
    for (size_t j = 0; j < nallowed; j++) {
      covered = covered || pattern_covers(allowed[j], declared[i]);
    }
    if (!covered) {
      *missing = declared[i];
      return true;
    }
  }
  return false;
}

static bool attach_check_effects(MsArena *arena, const MsManifest *scope, MsSpan alias, MsSpan id, MsSpan asker,
                                 const MsManifest *package, MsProjectError *error) {
  const MsSpan label = ms_span_starts_with_text(id, "workspace/")
                           ? ms_message_format(arena, "workspace member %S", ms_span_of(id.ptr + 10, id.len - 10))
                           : ms_message_format(arena, "package %S", id);
  const MsAllowedEffects *allowed = ms_project_find_key(scope->allowed_effects.ptr, scope->allowed_effects.len,
                                                        sizeof(MsAllowedEffects), alias);
  MsSpan missing = {0};
  if (effects_uncovered(allowed == NULL ? NULL : allowed->patterns, allowed == NULL ? 0 : allowed->count,
                        package->effects, package->neffects, &missing)) {
    return asker.len == 0
               ? ms_project_failf(arena, error,
                                  "%S may use %S, which this project does not allow; add `%S = [\"%S\"]` under "
                                  "[effects] in ms.toml if you trust it",
                                  label, missing, alias, missing)
               : ms_project_failf(arena, error,
                                  "%S may use %S, which %S does not allow for %S; %S would have to allow it "
                                  "under [effects], so ask its author, or require a version of %S that does not "
                                  "use %S",
                                  label, missing, asker, alias, asker, id, missing);
  }
  if (asker.len != 0 && effects_uncovered(scope->effects, scope->neffects, package->effects, package->neffects, &missing)) {
    return ms_project_failf(arena, error,
                            "%S may use %S, but %S declares only [%S]; a package cannot hand a "
                            "dependency effects it does not have itself",
                            label, missing, asker, ms_project_join_spans(arena, scope->effects, scope->neffects, ", ", true));
  }
  return true;
}

MS_LIST_DEFINE(PackageList, package_list, MsPackage)
MS_LIST_DEFINE(IdList, id_list, MsSpan)

typedef struct Wiring {
  MsArena *arena;
  MsWorkspace workspace;
  bool in_workspace;
  MsLockList lock;
  MsSpan cache;
  PackageList loaded;
  IdList chain;
  MsProjectError *error;
} Wiring;

bool ms_package_verify_file(MsArena *arena, const MsPackage *package, MsSpan relative, MsSpan bytes,
                            MsProjectError *error) {
  if (package->member) {
    return true;
  }
  const MsPackageFile *f = ms_project_find_key(package->files, package->nfiles, sizeof(MsPackageFile), relative);
  if (f == NULL) {
    return ms_project_failf(arena, error, "%S/%S is not in the locked package; run `ms install` to restore it",
                            package->key, relative);
  }
  uint8_t digest[MS_SHA256_HEX_LEN];
  ms_sha256_hex(bytes, digest);
  return ms_span_equal(ms_span_of(digest, sizeof(digest)), f->hash) ||
         ms_project_failf(arena, error, "%S/%S in the cache does not match ms.lock; run `ms install` to restore it",
                          package->key, relative);
}

static bool wire(Wiring *w, MsManifest *scope, MsSpan asker);

static MsManifest *read_package_manifest(Wiring *w, MsSpan id, MsSpan manifest_path) {
  MsManifest *package = MS_ARENA_NEW(w->arena, MsManifest);
  MsProjectError cause = {0};
  if (!ms_manifest_read(w->arena, manifest_path, package, &cause)) {
    (void)ms_project_failf(w->arena, w->error, "package %S: %S", id, ms_project_error_text(w->arena, &cause));
    return NULL;
  }
  return package;
}

static bool load_copy(Wiring *w, MsSpan id, const MsLockEntry *entry, MsPackage *out) {
  const MsSpan directory = ms_project_join(w->arena, w->cache, entry->sha256);
  if (!ms_dir_exists(directory)) {
    return ms_project_failf(w->arena, w->error,
                            "package %S (%S) is not in the cache %S; run `ms install` to download it",
                            id, entry->spec, directory);
  }
  *out = (MsPackage){.id = id, .key = ms_message_format(w->arena, "@%S", id), .spec = entry->spec};
  const MsSpan idx_path = ms_lock_index_path(w->arena, w->cache, entry->sha256);
  MsBytes idx_bytes = {0}, man_bytes = {0};
  if (!ms_file_read(idx_path, &idx_bytes)) {
    return ms_project_error_path(w->error, "open", idx_path, 2);
  }
  const MsSpan text = ms_arena_copy(w->arena, ms_bytes_span(&idx_bytes));
  ms_bytes_free(&idx_bytes);
  if (!ms_span_equal(ms_lock_hash_index(w->arena, text), entry->sha256)) {
    return ms_project_failf(w->arena, w->error,
                            "the index of package %S does not match ms.lock; run `ms install` to restore it", id);
  }
  size_t lines = 0;
  for (size_t i = 0; i < text.len; i++) {
    lines += text.ptr[i] == '\n';
  }
  out->files = MS_ARENA_NEW_ARRAY(w->arena, MsPackageFile, lines + 1);
  for (size_t i = 0, start = 0; i < text.len; i++) {
    if (text.ptr[i] == '\n') {
      MsSpan p = {0}, h = {0};
      if (ms_project_split_byte(ms_span_of(text.ptr + start, i - start), 0, &p, &h)) {
        out->files[out->nfiles++] = (MsPackageFile){.path = p, .hash = h};
      }
      start = i + 1;
    }
  }
  if (!ms_project_real_path(w->arena, directory, &out->root, w->error)) {
    return false;
  }
  const MsSpan manifest_path = ms_project_join(w->arena, out->root, ms_span_of_text("ms.toml"));
  if (!ms_file_read(manifest_path, &man_bytes)) {
    return ms_project_error_path(w->error, "open", manifest_path, 2);
  }
  const bool verified = ms_package_verify_file(w->arena, out, ms_span_of_text("ms.toml"), ms_bytes_span(&man_bytes), w->error);
  ms_bytes_free(&man_bytes);
  out->manifest = verified ? read_package_manifest(w, id, manifest_path) : NULL;
  if (out->manifest == NULL) {
    return false;
  }
  if (out->manifest->embeds.len != 0) {
    return ms_project_failf(w->arena, w->error, "package %S declares [embed]; a package holds source only", id);
  }
  MsSpan url = {0}, ref = {0}, msg = {0};
  if (ms_project_split_byte(entry->spec, '#', &url, &ref) &&
      !check_version(w->arena, "package", url, ref, out->manifest, &msg)) {
    return ms_project_error_message(w->error, msg);
  }
  if (out->manifest->path_dependencies.len != 0 || out->manifest->is_workspace) {
    return ms_project_failf(w->arena, w->error,
                            "package %S uses a path dependency or [workspace]; a fetched package depends on urls only", id);
  }
  id_list_push(&w->chain, id);
  const bool wired = wire(w, out->manifest, id);
  w->chain.len--;
  return wired;
}

static bool load_member(Wiring *w, MsSpan alias, MsSpan directory, MsSpan *id) {
  if (!w->in_workspace) {
    return ms_project_failf(w->arena, w->error,
                            "%S is a path dependency, but no ancestor ms.toml has [workspace] members "
                            "listing this project; add a workspace root or use a url dependency",
                            alias);
  }
  const MsWorkspaceMember *member = ms_workspace_member_by_dir(&w->workspace.members, directory);
  if (member == NULL) {
    return ms_project_failf(w->arena, w->error,
                            "%S points at %S, which is not a workspace member; list it under [workspace] "
                            "members in %S/ms.toml",
                            alias, directory, w->workspace.root);
  }
  *id = ms_message_format(w->arena, "workspace/%S", member->name);
  if (ms_project_span_in(w->chain.ptr, w->chain.len, *id)) {
    return ms_project_failf(w->arena, w->error,
                            "workspace member %S depends on itself through %S; members cannot form a cycle",
                            member->name, alias);
  }
  if (ms_project_find_key(w->loaded.ptr, w->loaded.len, sizeof(MsPackage), *id) != NULL) {
    return true;
  }
  MsPackage package = {.id = *id, .key = ms_message_format(w->arena, "@%S", *id),
                       .spec = ms_message_format(w->arena, "workspace member %S", member->name),
                       .root = member->root, .member = true};
  package.manifest = read_package_manifest(w, *id, ms_workspace_manifest(w->arena, member));
  if (package.manifest == NULL) {
    return false;
  }
  id_list_push(&w->chain, *id);
  const bool wired = wire(w, package.manifest, *id);
  w->chain.len--;
  if (wired) {
    package_list_push(&w->loaded, package);
  }
  return wired;
}

static const MsLockEntry *wire_locked_for(Wiring *w, const MsDependency *dep) {
  const MsSpan repo = ms_lock_repo_key(w->arena, dep->url);
  if (dep->kind != MS_SOURCE_VERSION) {
    return ms_project_find_key(w->lock.ptr, w->lock.len, sizeof(MsLockEntry),
                               ms_lock_copy_id(w->arena, dep->url, dep->reference));
  }
  const MsSpan prefix = ms_message_format(w->arena, "%S@", repo);
  const MsBucket bucket = ms_version_bucket(&dep->requirement.ver);
  for (size_t i = 0; i < w->lock.len; i++) {
    MsVersion version = {0};
    if (ms_lock_entry_in_bucket(w->arena, &w->lock.ptr[i], prefix, bucket, false, NULL, &version) &&
        ms_requirement_matches(&dep->requirement, &version)) {
      return &w->lock.ptr[i];
    }
  }
  return NULL;
}

static bool finish_wire(Wiring *w, MsManifest *scope, MsSpan alias, MsSpan id, MsSpan asker) {
  const MsPackage *package = ms_project_find_key(w->loaded.ptr, w->loaded.len, sizeof(MsPackage), id);
  if (!attach_check_effects(w->arena, scope, alias, id, asker, package->manifest, w->error)) {
    return false;
  }
  manifest_name_list_push(&scope->deps, (MsManifestName){.name = alias, .target = package->manifest->source});
  return true;
}

static bool wire(Wiring *w, MsManifest *scope, MsSpan asker) {
  if (w->chain.len >= kMaxDepth) {
    return ms_project_failf(w->arena, w->error, "packages nest more than %u deep at %S", (unsigned)kMaxDepth, asker);
  }
  for (size_t i = 0; i < scope->dependencies.len; i++) {
    const MsDependency *dep = &scope->dependencies.ptr[i];
    const MsLockEntry *entry = wire_locked_for(w, dep);
    if (entry == NULL) {
      return ms_project_failf(w->arena, w->error,
                              "ms.lock has no copy of %S for %S = %S; run `ms install` to resolve and pin it",
                              ms_lock_repo_key(w->arena, dep->url), dep->name, dependency_describe(w->arena, dep));
    }
    if (ms_project_span_in(w->chain.ptr, w->chain.len, entry->id)) {
      return ms_project_failf(w->arena, w->error, "package %S depends on itself", entry->id);
    }
    if (ms_project_find_key(w->loaded.ptr, w->loaded.len, sizeof(MsPackage), entry->id) == NULL) {
      MsPackage package = {0};
      if (!load_copy(w, entry->id, entry, &package)) {
        return false;
      }
      package_list_push(&w->loaded, package);
    }
    if (!finish_wire(w, scope, dep->name, entry->id, asker)) {
      return false;
    }
  }
  for (size_t i = 0; i < scope->path_dependencies.len; i++) {
    MsSpan id = {0};
    const MsManifestName *dep = &scope->path_dependencies.ptr[i];
    if (!load_member(w, dep->name, dep->target, &id) || !finish_wire(w, scope, dep->name, id, asker)) {
      return false;
    }
  }
  return true;
}

static bool attach_in(Wiring *w, MsManifest *project) {
  _Static_assert(offsetof(MsPackage, id) == 0 && offsetof(MsPackageFile, path) == 0, "key must be at offset 0");
  MsSpan lock_error = {0};
  const MsSpan manifest_path = ms_project_join(w->arena, project->root, ms_span_of_text("ms.toml"));
  if (!ms_workspace_find(w->arena, manifest_path, &w->workspace, &w->in_workspace, w->error)) {
    return false;
  }
  for (size_t round = 0; round < 2; round++) {
    const size_t count = round == 0 ? project->dependencies.len : project->path_dependencies.len;
    for (size_t i = 0; i < count; i++) {
      const MsSpan alias = round == 0 ? project->dependencies.ptr[i].name : project->path_dependencies.ptr[i].name;
      if (ms_path_kind(ms_project_join(w->arena, project->root, alias)) != MS_PATH_MISSING) {
        return ms_project_failf(w->arena, w->error,
                                "the project has a file or directory named %S, which is also a dependency "
                                "name; rename it, names starting with @ are reserved for packages",
                                alias);
      }
    }
  }
  if (!ms_lock_read(w->arena, w->in_workspace ? w->workspace.root : project->root, &w->lock, &lock_error)) {
    return ms_project_error_message(w->error, lock_error);
  }
  w->cache = ms_lock_cache_dir(w->arena);
  if (!wire(w, project, (MsSpan){0})) {
    return false;
  }
  ms_sort((uint8_t *)w->loaded.ptr, w->loaded.len, sizeof(MsPackage), ms_sort_compare_spans, NULL);
  project->packages = MS_PROJECT_DUP(MsPackage, w->arena, w->loaded.ptr, w->loaded.len);
  project->npackages = w->loaded.len;
  return true;
}

bool ms_package_attach(MsArena *arena, MsManifest *project, MsProjectError *error) {
  if (project->dependencies.len == 0 && project->path_dependencies.len == 0) {
    return true;
  }
  Wiring w = {.arena = arena, .error = error};
  const bool ok = attach_in(&w, project);
  package_list_free(&w.loaded);
  id_list_free(&w.chain);
  ms_lock_list_free(&w.lock);
  ms_workspace_free(&w.workspace);
  return ok;
}
