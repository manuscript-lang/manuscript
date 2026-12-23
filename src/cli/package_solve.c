/* cli/package_solve.c: the dependency solver behind `ms install`, `ms add` and `ms update`, the text of ms.lock, and the
 * file index a fetched package is hashed by. */
#include "cli/package_solve.h"

#include "base/file.h"
#include "base/sha256.h"
#include "compiler/project/project_internal.h"

enum { kMaxPackageBytes = 64 << 20, kMaxRounds = 64 };

MsSpan ms_lock_text(MsArena *arena, const MsLockEntry *entries, size_t count) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "# Written by `ms install`. Commit it: it pins each package to a commit and a "
                                 "content hash.\n");
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_printf(&text, "\"%.*s\" = \"%.*s %.*s sha256:%.*s\"\n", (int)entries[i].id.len,
                       (const char *)entries[i].id.ptr, (int)entries[i].spec.len, (const char *)entries[i].spec.ptr,
                       (int)entries[i].revision.len, (const char *)entries[i].revision.ptr,
                       (int)entries[i].sha256.len, (const char *)entries[i].sha256.ptr);
  }
  return ms_message_take_builder(arena, &text);
}

static bool collect_dir(MsArena *arena, MsSpanList *files, MsSpan directory, MsSpan prefix, MsSpan *error) {
  MsDirEntryList entries = {0};
  if (!ms_project_dir_list(directory, &entries, NULL, NULL)) {
    return ms_project_fail_spanf(arena, error, "read directory %S: cannot list it", directory);
  }
  bool ok = true;
  for (size_t i = 0; ok && i < entries.len; i++) {
    const MsSpan name = ms_string_span(&entries.ptr[i].name);
    if (prefix.len == 0 && ms_span_is_text(name, ".git")) continue;
    const MsSpan relative = ms_message_format(arena, "%S%S", prefix, name);
    if (entries.ptr[i].kind == MS_PATH_SYMLINK) {
      ok = ms_project_fail_spanf(arena, error,
                                 "package contains the symbolic link %S; a package holds regular files only", relative);
    } else if (entries.ptr[i].kind == MS_PATH_DIRECTORY) {
      ok = collect_dir(arena, files, ms_project_join(arena, directory, name),
                       ms_message_format(arena, "%S/", relative), error);
    } else {
      ms_span_list_push(files, relative);
    }
  }
  ms_dir_entries_free(&entries);
  return ok;
}

bool ms_lock_index_tree(MsArena *arena, MsSpan directory, MsSpan *index, MsSpan *error) {
  MsSpanList files = {0};
  if (!collect_dir(arena, &files, directory, (MsSpan){0}, error)) {
    ms_span_list_free(&files);
    return false;
  }
  ms_project_sort_spans(files.ptr, files.len, sizeof(MsSpan));
  MsStrBuild text = ms_strbuild_new();
  size_t total = 0;
  bool ok = true;
  for (size_t i = 0; ok && i < files.len; i++) {
    MsBytes bytes = {0};
    if (!ms_file_read(ms_project_join(arena, directory, files.ptr[i]), &bytes)) {
      ok = ms_project_fail_spanf(arena, error, "read %S: cannot read it", files.ptr[i]);
    } else {
      total += bytes.len;
      uint8_t digest[MS_SHA256_HEX_LEN];
      ms_sha256_hex(ms_bytes_span(&bytes), digest);
      ms_strbuild_append(&text, files.ptr[i]);
      ms_strbuild_append_byte(&text, 0);
      ms_strbuild_append(&text, ms_span_of(digest, sizeof(digest)));
      ms_strbuild_append_byte(&text, '\n');
      ms_bytes_free(&bytes);
      if (total > kMaxPackageBytes) {
        ok = ms_project_fail_spanf(arena, error, "package is larger than %u MiB; a package holds source only",
                                   (unsigned)(kMaxPackageBytes >> 20));
      }
    }
  }
  ms_span_list_free(&files);
  if (ok) *index = ms_message_take_builder(arena, &text);
  else ms_strbuild_free(&text);
  return ok;
}

/* ---- dependency solver ---- */

typedef struct Ask { MsSpan asker, alias, repo; const MsDependency *dep; bool nested; } Ask;
typedef struct Group { MsSpan repo; bool has_bucket; MsBucket bucket; } Group;
typedef struct Choice { Group group; MsSpan url, reference; } Choice;
typedef struct Download { MsSpan url, reference; MsFetched fetched; } Download;
typedef struct VersionTag { MsVersion version; MsSpan tag; } VersionTag;
typedef struct TagSet { MsSpan repo; VersionTag *tags; size_t count; } TagSet;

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
         (!a->has_bucket || ms_bucket_compare(a->bucket, b->bucket) == 0);
}

static const Download *find_download(const Solver *s, MsSpan url, MsSpan reference) {
  for (size_t i = 0; i < s->downloads.len; i++) {
    const Download *d = &s->downloads.ptr[i];
    if (ms_span_equal(d->url, url) && ms_span_equal(d->reference, reference)) return d;
  }
  return NULL;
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
  if (cached != NULL) return cached;
  MsSpan *names = NULL;
  size_t n = 0;
  if (!s->request->remote->tags(s->request->remote->self, s->arena, url, &names, &n, s->error)) return NULL;
  TagSet set = {.repo = repo, .tags = MS_ARENA_NEW_ARRAY(s->arena, VersionTag, n + 1)};
  for (size_t i = 0; i < n; i++) {
    VersionTag entry = {.tag = names[i]};
    if (!ms_version_of_tag(s->arena, names[i], &entry.version)) continue;
    for (size_t j = 0; j < set.count; j++) {
      if (ms_version_compare(&set.tags[j].version, &entry.version) == 0) {
        (void)ms_project_fail_spanf(s->arena, s->error,
                                    "%S has both %S and %S for version %S; delete one of the tags",
                                    url, set.tags[j].tag, names[i], ms_version_text(s->arena, &entry.version));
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
    if (ms_span_equal(s->request->old[i].spec, spec)) return &s->request->old[i];
  }
  return NULL;
}

static const Download *ensure_download(Solver *s, MsSpan url, MsSpan reference, const MsLockEntry *locked, bool nested) {
  const Download *hit = find_download(s, url, reference);
  if (hit != NULL) return hit;
  Download entry = {.url = url, .reference = reference};
  if (!s->request->remote->fetch(s->request->remote->self, s->arena, url, reference, locked, nested, &entry.fetched,
                                 s->error)) {
    return NULL;
  }
  if (!ms_package_check_version(s->arena, url, reference, entry.fetched.manifest, s->error)) {
    ms_manifest_free(entry.fetched.manifest);
    return NULL;
  }
  download_list_push(&s->downloads, entry);
  return &s->downloads.ptr[s->downloads.len - 1];
}

static bool pick_pin(Solver *s, MsSpan repo, const Ask *const *pins, size_t npins, Choice *out) {
  const Ask *by = NULL;
  MsSpan commit = {0};
  for (size_t i = 0; i < npins; i++) {
    const Ask *ask = pins[i];
    const MsSpan reference = ask->dep->reference;
    const MsLockEntry *locked = ms_project_span_in(s->request->update, s->request->nupdate, ask->alias)
                                    ? NULL : locked_for(s, ask->dep->url, reference);
    const Download *dl = ensure_download(s, ask->dep->url, reference, locked, ask->nested);
    if (dl == NULL) return false;
    const MsSpan found = dl->fetched.entry.revision;
    if (by == NULL) {
      *out = (Choice){.group = {.repo = repo}, .url = ask->dep->url, .reference = reference};
      by = ask;
      commit = found;
      continue;
    }
    if (!ms_span_equal(commit, found)) {
      return ms_project_fail_spanf(s->arena, s->error,
                                   "%S is pinned to %S by %S and to %S by %S, which are different commits; pin one",
                                   repo, ms_dependency_describe(s->arena, by->dep), by->asker,
                                   ms_dependency_describe(s->arena, ask->dep), ask->asker);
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
    if (!ms_requirement_matches(&members[i]->dep->requirement, v)) return false;
  }
  return true;
}

static bool pick_bucket(Solver *s, MsSpan repo, MsBucket bucket, const Ask *const *wants, size_t nwants, ChoiceList *next) {
  const Ask **members = MS_ARENA_NEW_ARRAY(s->arena, const Ask *, nwants);
  size_t n = 0;
  bool updating = false;
  for (size_t i = 0; i < nwants; i++) {
    if (ms_bucket_compare(ms_version_bucket(&wants[i]->dep->requirement.ver), bucket) == 0) {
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
    if (listed == NULL) return false;
    for (size_t i = listed->count; i > 0; i--) {
      const VersionTag *entry = &listed->tags[i - 1];
      if (ms_bucket_compare(ms_version_bucket(&entry->version), bucket) == 0 && all_satisfy(members, n, &entry->version)) {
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
                                     ms_dependency_describe(s->arena, members[i]->dep));
        for (size_t j = 0; j < listed->count; j++) {
          const VersionTag *e = &listed->tags[j];
          by_one = by_one || (ms_bucket_compare(ms_version_bucket(&e->version), bucket) == 0 &&
                              ms_requirement_matches(&members[i]->dep->requirement, &e->version));
        }
      }
      MsSpan *avail = MS_ARENA_NEW_ARRAY(s->arena, MsSpan, listed->count + 1);
      for (size_t i = 0; i < listed->count; i++) avail[i] = ms_version_text(s->arena, &listed->tags[i].version);
      const MsSpan asked_text = ms_project_join_spans(s->arena, asked, n, " and ", false);
      const MsSpan joined = ms_project_join_spans(s->arena, avail, listed->count, ", ", false);
      if (n > 1 && by_one) {
        return ms_project_fail_spanf(s->arena, s->error, "%S: %S; no tag satisfies all of them (tags: %S)",
                                     repo, asked_text, joined);
      }
      return ms_project_fail_spanf(s->arena, s->error, "no tag of %S satisfies %S (tags: %S)", repo, asked_text,
                                   listed->count == 0 ? ms_span_of_text("none") : joined);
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
  for (size_t i = 0; i < nlist; i++) (list[i]->dep->kind == MS_SOURCE_VERSION ? wants : pins)[list[i]->dep->kind == MS_SOURCE_VERSION ? nwants++ : npins++] = list[i];
  if (npins > 0 && nwants > 0) {
    return ms_project_fail_spanf(s->arena, s->error,
                                 "%S is needed at %S by %S and at %S by %S; use one kind of dependency for "
                                 "a repository, either pinned with tag or sha or by version",
                                 repo, ms_dependency_describe(s->arena, pins[0]->dep), pins[0]->asker,
                                 ms_dependency_describe(s->arena, wants[0]->dep), wants[0]->asker);
  }
  if (npins > 0) {
    Choice pinned = {0};
    if (!pick_pin(s, repo, pins, npins, &pinned)) return false;
    choice_list_push(next, pinned);
    return true;
  }
  MsBucket seen[64];
  size_t count = 0;
  for (size_t i = 0; i < nwants; i++) {
    const MsBucket b = ms_version_bucket(&wants[i]->dep->requirement.ver);
    size_t j = 0;
    while (j < count && ms_bucket_compare(seen[j], b) != 0) j++;
    if (j == count && count < 64) seen[count++] = b;
  }
  for (size_t i = 1; i < count; i++) {
    for (size_t j = i; j > 0 && ms_bucket_compare(seen[j], seen[j - 1]) < 0; j--) {
      const MsBucket swap = seen[j];
      seen[j] = seen[j - 1];
      seen[j - 1] = swap;
    }
  }
  for (size_t i = 0; i < count; i++) {
    if (!pick_bucket(s, repo, seen[i], wants, nwants, next)) return false;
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
  for (size_t i = 0; i < s->asks.len; i++) by_repo[i] = &s->asks.ptr[i];
  ms_sort((uint8_t *)by_repo, s->asks.len, sizeof(const Ask *), compare_ask_by_repo, NULL);
  for (size_t start = 0, end; start < s->asks.len; start = end) {
    const MsSpan repo = by_repo[start]->repo;
    for (end = start + 1; end < s->asks.len && ms_span_equal(by_repo[end]->repo, repo); end++) {}
    if (!pick_repo(s, repo, by_repo + start, end - start, next)) return false;
  }
  for (size_t i = 0; i < next->len; i++) {
    const Choice *c = &next->ptr[i];
    bool nested = false, updating = false;
    for (size_t j = 0; j < s->asks.len; j++) {
      if (!ms_span_equal(s->asks.ptr[j].repo, c->group.repo)) continue;
      nested = nested || s->asks.ptr[j].nested;
      updating = updating || ms_project_span_in(s->request->update, s->request->nupdate, s->asks.ptr[j].alias);
    }
    const MsLockEntry *locked = updating ? NULL : locked_for(s, c->url, c->reference);
    if (ensure_download(s, c->url, c->reference, locked, nested) == NULL) return false;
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
    if (dl == NULL) continue;
    MsCopy copy = {.id = ms_lock_copy_id(s->arena, c->url, c->reference), .url = c->url, .reference = c->reference,
                   .entry = dl->fetched.entry, .manifest = dl->fetched.manifest};
    copy.entry.id = copy.id;
    copy.entry.spec = ms_message_format(s->arena, "%S#%S", c->url, c->reference);
    const MsCopy *hit = ms_project_find_key(out->copies, out->ncopies, sizeof(MsCopy), copy.id);
    out->copies[hit != NULL ? (size_t)(hit - out->copies) : out->ncopies++] = copy;
  }
  ms_project_sort_spans(out->copies, out->ncopies, sizeof(MsCopy));
  out->roots = MS_ARENA_NEW_ARRAY(s->arena, MsRootName, s->asks.len + 1);
  for (size_t i = 0; i < s->asks.len; i++) {
    const Ask *ask = &s->asks.ptr[i];
    if (ms_project_find_key(s->request->roots, s->request->nroots, sizeof(MsRoot), ask->asker) == NULL) continue;
    const Group g = {.repo = ask->repo, .has_bucket = ask->dep->kind == MS_SOURCE_VERSION,
                     .bucket = ask->dep->kind == MS_SOURCE_VERSION ? ms_version_bucket(&ask->dep->requirement.ver) : (MsBucket){0}};
    const Choice *choice = NULL;
    for (size_t k = 0; k < s->chosen.len && choice == NULL; k++) {
      if (group_equal(&s->chosen.ptr[k].group, &g)) choice = &s->chosen.ptr[k];
    }
    if (choice == NULL) return ms_project_fail_spanf(s->arena, s->error, "%S was not resolved", ask->alias);
    const MsRootName name = {.alias = ask->alias, .id = ms_lock_copy_id(s->arena, choice->url, choice->reference)};
    const MsRootName *hit = ms_project_find_key(out->roots, out->nroots, sizeof(MsRootName), name.alias);
    out->roots[hit != NULL ? (size_t)(hit - out->roots) : out->nroots++] = name;
  }
  ms_project_sort_spans(out->roots, out->nroots, sizeof(MsRootName));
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
      if (dl != NULL) add_asks(&solver, ms_lock_copy_id(arena, c->url, c->reference), dl->fetched.manifest, true);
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
  for (size_t i = 0; i < solver.downloads.len; i++) {
    MsManifest *m = solver.downloads.ptr[i].fetched.manifest;
    bool kept = false;
    for (size_t j = 0; ok && !kept && j < out->ncopies; j++) kept = out->copies[j].manifest == m;
    if (!kept) ms_manifest_free(m);
  }
  ask_list_free(&solver.asks);
  choice_list_free(&solver.chosen);
  download_list_free(&solver.downloads);
  tag_set_list_free(&solver.tags);
  return ok;
}
