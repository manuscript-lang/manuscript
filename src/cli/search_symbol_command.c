/* cli/search_symbol_command.c: `ms search`. */
#include "cli/search_symbol_command.h"

#include <stdio.h>

#include "base/cstr.h"
#include "base/message.h"
#include "base/utf8.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "cli/invocation.h"
#include "cli/search_project.h"
#include "tooling/guide.h"
#include "tooling/search_text.h"
#include "tooling/diag_json.h"

enum { DEFAULT_LIMIT = 5, MAX_LIMIT = 10, OUTPUT_BUDGET = 3500, USES_SHOWN = 5 };

typedef MsSymbolMatch Described;
typedef MsSymbolMatches DescribedList;
#define described_list_push ms_symbol_matches_push

static MsSpan clip(MsArena *arena, MsSpan text, size_t limit) {
  if (ms_utf8_count(text.ptr, text.len) <= limit) {
    return text;
  }
  return ms_message_format(arena, "%S\xE2\x80\xA6", ms_span_of(text.ptr, ms_utf8_offset_of(text.ptr, text.len, limit - 1)), (MsSpan){0});
}

/* ---- name_rank: how well a name matches a query ---- */

static MsSpan fold(MsArena *arena, MsSpan s) {
  if (s.len == 0) {
    return (MsSpan){0};
  }
  uint8_t *buf = (uint8_t *)ms_arena_alloc(arena, s.len, 1);
  size_t len = 0;
  for (size_t i = 0; i < s.len; i++) {
    const uint8_t c = s.ptr[i];
    if (c == '_' || c == '.' || c == ' ') {
      continue;
    }
    buf[len++] = c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
  }
  return ms_span_of(buf, len);
}

static MsSpans split_ident_words(MsArena *arena, MsSpan s) {
  MsSpans words = {0};
  if (s.len == 0) {
    return words;
  }
  uint8_t *buf = (uint8_t *)ms_arena_alloc(arena, s.len, 1);
  size_t start = 0;
  size_t len = 0;
  uint8_t prev = 0;
  for (size_t i = 0; i < s.len; i++) {
    const uint8_t c = s.ptr[i];
    const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (alnum) {
      const bool upper = c >= 'A' && c <= 'Z';
      const bool prev_lower = prev >= 'a' && prev <= 'z';
      if (upper && i > 0 && prev_lower && len > start) {
        ms_spans_push(arena, &words, ms_span_of(buf + start, len - start));
        start = len;
      }
      buf[len++] = upper ? (uint8_t)(c + 32) : c;
    } else if (len > start) {
      ms_spans_push(arena, &words, ms_span_of(buf + start, len - start));
      start = len;
    }
    prev = c;
  }
  if (len > start) {
    ms_spans_push(arena, &words, ms_span_of(buf + start, len - start));
  }
  return words;
}

static int word_bag_rank(MsArena *arena, MsSpan name, MsSpan query) {
  size_t sp = 0;
  if (!ms_span_find(query, ms_span_of_text(" "), &sp)) {
    return -1;
  }
  const MsSpans qwords = split_ident_words(arena, query);
  if (qwords.len < 2) {
    return -1;
  }
  const MsSpans nwords = split_ident_words(arena, name);
  if (nwords.len == 0) {
    return -1;
  }
  bool all_exact = true;
  for (size_t q = 0; q < qwords.len; q++) {
    int best = 0;
    for (size_t n = 0; n < nwords.len; n++) {
      if (ms_span_equal(nwords.ptr[n], qwords.ptr[q]) || ms_text_is_inflection(nwords.ptr[n], qwords.ptr[q])) {
        best = 2;
        break;
      }
      if (qwords.ptr[q].len >= 2 && ms_span_starts_with(nwords.ptr[n], qwords.ptr[q])) {
        best = best < 1 ? 1 : best;
      }
    }
    if (best == 0) {
      return -1;
    }
    all_exact = all_exact && best == 2;
  }
  return all_exact ? 1 : 2;
}

static int loose_rank(MsArena *arena, MsSpan name, MsSpan query) {
  if (query.len == 0) {
    return -1;
  }
  size_t at = 0;
  if (ms_span_equal(name, query)) {
    return 0;
  }
  if (ms_span_starts_with(name, query)) {
    return 1;
  }
  if (ms_span_find(name, query, &at)) {
    return 2;
  }
  if (query.len >= 3 && name.len > 0 && name.ptr[0] == query.ptr[0] && ms_text_is_subsequence(query, name)) {
    return 3;
  }
  if (query.len >= 5 && (ms_text_edit_distance(arena, name, query, 2) <= 2 ||
                         (name.len > query.len && ms_text_edit_distance(arena, ms_span_of(name.ptr, query.len), query, 2) <= 2))) {
    return 4;
  }
  return -1;
}

/* 0 exact, 1 prefix/all-words, 2 substring, 3 ordered subsequence, 4 near miss; -1 means no match. */
int ms_symbol_name_rank(MsArena *arena, MsSpan name, MsSpan query) {
  const MsSpan folded = fold(arena, query);
  MsSpan own = name;
  for (size_t i = name.len; i > 0; i--) {
    if (name.ptr[i - 1] == '.') {
      own = ms_span_of(name.ptr + i, name.len - i);
      break;
    }
  }
  int best = loose_rank(arena, fold(arena, name), folded);
  const int other = loose_rank(arena, fold(arena, own), folded);
  if (other >= 0 && (best < 0 || other < best)) {
    best = other;
  }
  if (best < 0 || best > 1) {
    const int bag = word_bag_rank(arena, name, query);
    if (bag >= 0 && (best < 0 || bag < best)) {
      best = bag;
    }
  }
  return best;
}

/* ---- the standard-library matches ---- */

static bool is_member_kind(MsSpan kind) {
  return ms_span_is_text(kind, "operation") || ms_span_is_text(kind, "field") || ms_span_is_text(kind, "case");
}

static int64_t compare_described(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Described *x = (const Described *)(const void *)a;
  const Described *y = (const Described *)(const void *)b;
  if (x->rank != y->rank) {
    return (int64_t)x->rank - (int64_t)y->rank;
  }
  if (x->is_member != y->is_member) {
    return x->is_member ? 1 : -1;
  }
  if (x->project != y->project) {
    return x->project ? -1 : 1;
  }
  if (x->score != y->score) {
    return y->score < x->score ? -1 : 1;
  }
  return ms_span_compare(x->name, y->name);
}

static MsSpan format_effects(MsArena *arena, const MsGuideMatch *m) {
  if ((!ms_span_is_text(m->kind, "fn") && !ms_span_is_text(m->kind, "operation")) || m->effects.len == 0) {
    return ms_span_of_text("");
  }
  MsStrBuild effects = ms_strbuild_new();
  ms_strbuild_append_text(&effects, "effects: ");
  for (size_t e = 0; e < m->effects.len; e++) {
    ms_strbuild_append_text(&effects, e > 0 ? ", " : "");
    ms_strbuild_append(&effects, m->effects.ptr[e]);
  }
  const MsSpan result = ms_arena_copy(arena, ms_strbuild_span(&effects));
  ms_strbuild_free(&effects);
  return result;
}

static DescribedList library_matches(MsArena *arena, const MsGuide *guide, MsSpan query, size_t words, size_t limit, size_t project) {
  const MsGuideMatches concept = ms_guide_search(arena, guide, query, 50);
  DescribedList library = {0};
  for (size_t i = 0; i < concept.len; i++) {
    const MsGuideMatch *m = &concept.ptr[i];
    const int path = ms_symbol_name_rank(arena, m->path, query);
    const int own = ms_symbol_name_rank(arena, m->name, query);
    const int rank = own >= 0 && (path < 0 || own < path) ? own : path;
    if (rank < 0) {
      continue;
    }
    described_list_push(arena, &library,
                        (Described){.name = m->path, .kind = m->kind, .definition = ms_message_format(arena, "std:%S", m->module, (MsSpan){0}),
                                    .type = ms_text_one_spaced(arena, m->signature), .doc = m->doc,
                                    .effects = format_effects(arena, m), .rank = (size_t)rank, .score = m->score,
                                    .is_member = is_member_kind(m->kind)});
  }
  if (words > 1 || (library.len == 0 && project == 0)) {
    /* Words rather than a name: top up with the meaning-based ranking. */
    const size_t named = library.len;
    for (size_t i = 0; i < concept.len; i++) {
      bool seen = false;
      for (size_t k = 0; k < named && !seen; k++) {
        seen = ms_span_equal(library.ptr[k].name, concept.ptr[i].path);
      }
      if (seen) {
        continue;
      }
      const MsGuideMatch *m = &concept.ptr[i];
      described_list_push(arena, &library,
                          (Described){.name = m->path, .kind = m->kind, .definition = ms_message_format(arena, "std:%S", m->module, (MsSpan){0}),
                                      .type = ms_text_one_spaced(arena, m->signature), .doc = m->doc,
                                      .effects = format_effects(arena, m), .rank = 5, .score = m->score,
                                      .is_member = is_member_kind(m->kind)});
    }
  }
  if (library.len > 1) {
    ms_sort((uint8_t *)library.ptr, library.len, sizeof(Described), compare_described, NULL);
  }
  if (library.len > limit) {
    library.len = limit;
  }
  return library;
}

static void print_uses(MsArena *arena, MsStrBuild *out, const MsSpans *uses) {
  ms_strbuild_append(out, ms_message_format(arena, "  used (%z)", uses->len));
  for (size_t i = 0; i < uses->len && i < USES_SHOWN; i++) {
    ms_strbuild_append_text(out, i == 0 ? ": " : ", ");
    ms_strbuild_append(out, uses->ptr[i]);
  }
  ms_strbuild_append_text(out, uses->len > USES_SHOWN ? ", ...\n" : "\n");
}

static void print_text(MsArena *arena, const DescribedList *described, size_t project_total) {
  MsStrBuild out = ms_strbuild_new();
  for (size_t i = 0; i < described->len; i++) {
    const Described *m = &described->ptr[i];
    ms_strbuild_append(&out, ms_message_format(arena, "%S  %S  %S\n", m->name, m->kind, m->definition));
    const MsSpan self = ms_message_format(arena, "%S %S", m->name, m->name);
    if (m->type.len > 0 && !ms_span_equal(m->type, self)) {
      ms_strbuild_append(&out, ms_message_format(arena, "  %S\n", clip(arena, m->type, 200), (MsSpan){0}));
    }
    if (m->doc.len > 0) {
      ms_strbuild_append(&out, ms_message_format(arena, "  // %S\n", clip(arena, ms_text_one_spaced(arena, m->doc), 160), (MsSpan){0}));
    }
    if (m->effects.len > 0) {
      ms_strbuild_append(&out, ms_message_format(arena, "  %S\n", m->effects, (MsSpan){0}));
    }
    if (m->project) {
      print_uses(arena, &out, &m->uses);
    } else {
      if (ms_span_starts_with_text(m->definition, "std:@std/")) {
        size_t dot = 0;
        if (ms_span_find(m->name, ms_span_of_text("."), &dot) && dot + 1 < m->name.len) {
          MsSpan sym = ms_span_of(m->name.ptr + dot + 1, m->name.len - dot - 1);
          size_t dot2 = 0;
          if (ms_span_find(sym, ms_span_of_text("."), &dot2)) {
            sym = ms_span_of(sym.ptr, dot2);
          }
          size_t br = 0;
          if (ms_span_find(sym, ms_span_of_text("["), &br)) {
            sym = ms_span_of(sym.ptr, br);
          }
          const MsSpan mod = ms_span_of(m->definition.ptr + 4, m->definition.len - 4);
          ms_strbuild_append(&out, ms_message_format(arena, "  import %S from \"%S\"\n", sym, mod));
        }
      }
      ms_strbuild_append(&out, ms_message_format(arena, "  details: ms search %S\n", m->name, (MsSpan){0}));
    }
  }
  size_t shown = 0;
  for (size_t i = 0; i < described->len; i++) {
    shown += described->ptr[i].project ? 1 : 0;
  }
  if (project_total > shown) {
    ms_strbuild_append(&out, ms_message_format(arena, "+%z more project matches; use a longer name or --limit\n", (project_total - shown)));
  }
  MsSpan text = ms_strbuild_span(&out);
  if (text.len > OUTPUT_BUDGET) {
    size_t cut = OUTPUT_BUDGET;
    while (cut > 0 && (text.ptr[cut] & 0xC0) == 0x80) {
      cut--;
    }
    (void)fwrite(text.ptr, 1, cut, stdout);
    (void)fputs("\n[... output cut; use a longer name ...]\n", stdout);
  } else {
    (void)fwrite(text.ptr, 1, text.len, stdout);
  }
  ms_strbuild_free(&out);
}

static void print_json(MsArena *scratch, MsSpan query, const DescribedList *described, size_t project_total) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_text(&out, "{\n  \"format\": 1,\n  \"query\": ");
  ms_json_string(&out, query);
  ms_strbuild_append(&out, ms_message_format(scratch, ",\n  \"project_total\": %z,\n  \"matches\": ", project_total));
  if (described->len == 0) {
    ms_strbuild_append_text(&out, "[]");
  } else {
    ms_strbuild_append_text(&out, "[\n");
    for (size_t i = 0; i < described->len; i++) {
      const Described *m = &described->ptr[i];
      ms_strbuild_append_text(&out, "    {\n      \"name\": ");
      ms_json_string(&out, m->name);
      ms_strbuild_append_text(&out, ",\n      \"kind\": ");
      ms_json_string(&out, m->kind);
      ms_strbuild_append_text(&out, ",\n      \"definition\": ");
      ms_json_string(&out, m->definition);
      if (m->type.len > 0) {
        ms_strbuild_append_text(&out, ",\n      \"type\": ");
        ms_json_string(&out, m->type);
      }
      if (m->doc.len > 0) {
        ms_strbuild_append_text(&out, ",\n      \"doc\": ");
        ms_json_string(&out, m->doc);
      }
      if (m->effects.len > 0) {
        ms_strbuild_append_text(&out, ",\n      \"effects\": ");
        ms_json_string(&out, m->effects);
      }
      if (m->project) {
        ms_strbuild_append_text(&out, ",\n      \"uses\": ");
        if (m->uses.len == 0) {
          ms_strbuild_append_text(&out, "[]");
        } else {
          ms_strbuild_append_text(&out, "[\n");
          for (size_t u = 0; u < m->uses.len; u++) {
            ms_strbuild_append_text(&out, "        ");
            ms_json_string(&out, m->uses.ptr[u]);
            ms_strbuild_append_text(&out, u + 1 < m->uses.len ? ",\n" : "\n");
          }
          ms_strbuild_append_text(&out, "      ]");
        }
      }
      ms_strbuild_append_text(&out, m->project ? ",\n      \"origin\": \"project\"\n    }" : ",\n      \"origin\": \"std\"\n    }");
      ms_strbuild_append_text(&out, i + 1 < described->len ? ",\n" : "\n");
    }
    ms_strbuild_append_text(&out, "  ]");
  }
  ms_strbuild_append_text(&out, "\n}\n");
  (void)fwrite(out.bytes.ptr, 1, out.bytes.len, stdout);
  ms_strbuild_free(&out);
}

int ms_search_symbol_command(int argc, char **argv) {
  MsArena arena = ms_arena_new();
  MsSpans names = {0};
  size_t limit = DEFAULT_LIMIT;
  bool json = false;
  int status = 0;
  for (int i = 0; i < argc && status == 0; i++) {
    MsSpan arg = ms_span_of_text(argv[i]);
    MsSpan inline_value = {0};
    bool has_inline = false;
    size_t at = 0;
    if (ms_span_starts_with_text(arg, "--limit=") && ms_span_find(arg, ms_span_of_text("="), &at)) {
      inline_value = ms_span_of(arg.ptr + at + 1, arg.len - at - 1);
      arg = ms_span_of_text("--limit");
      has_inline = true;
    }
    if (ms_span_is_text(arg, "--json")) {
      json = true;
    } else if (ms_span_is_text(arg, "--limit")) {
      MsSpan value = inline_value;
      if (!has_inline) {
        i++;
        value = i < argc ? ms_span_of_text(argv[i]) : (MsSpan){0};
      }
      int64_t n = 0;
      if (value.len == 0 || !ms_invocation_parse_int(value, &n) || n < 1) {
        status = ms_usage_error(&arena, ms_span_of_text("ms search: --limit needs a positive number, e.g. ms search Config --limit 3"));
      } else {
        limit = (size_t)n < MAX_LIMIT ? (size_t)n : MAX_LIMIT;
      }
    } else if (arg.len > 0 && arg.ptr[0] == '-') {
      status = ms_usage_error(&arena, ms_message_format(&arena, "unknown option %S for ms search; run 'ms help search' for its options", arg, (MsSpan){0}));
    } else {
      ms_spans_push(&arena, &names, arg);
    }
  }
  if (status != 0) {
    ms_arena_free(&arena);
    return status;
  }
  MsNames interned;
  ms_names_init(&interned);
  MsGuide guide = {0};
  ms_guide_build(&arena, &interned, &guide);
  bool blank = true;
  MsStrBuild joined = ms_strbuild_new();
  size_t words = names.len;
  for (size_t i = 0; i < names.len; i++) {
    MsSpan t = names.ptr[i];
    for (size_t k = 0; k < t.len; k++) {
      blank = blank && ms_text_is_blank(t.ptr[k]);
    }
    ms_strbuild_append_text(&joined, i > 0 ? " " : "");
    ms_strbuild_append(&joined, t);
  }
  const MsSpan query = ms_arena_copy(&arena, ms_strbuild_span(&joined));
  ms_strbuild_free(&joined);
  if (blank) {
    const MsSpan index = ms_guide_index(&arena, &guide);
    (void)fwrite(index.ptr, 1, index.len, stdout);
  } else {
    MsSpan page = {0};
    MsSpan error = {0};
    size_t project_total = 0;
    MsProjectScan scan = {0};
    DescribedList described = ms_search_project_scan(&arena, query, limit, &scan, &project_total);
    bool exact = false;
    for (size_t i = 0; i < described.len; i++) {
      exact = exact || described.ptr[i].rank == 0;
    }
    if (words == 1 && !json && !exact && ms_guide_page(&arena, &guide, query, &page, &error)) {
      (void)fwrite(page.ptr, 1, page.len, stdout);
    } else {
      const DescribedList library = library_matches(&arena, &guide, query, words, limit, described.len);
      for (size_t i = 0; i < library.len; i++) {
        described_list_push(&arena, &described, library.ptr[i]);
      }
      if (described.len > 1) {
        ms_sort((uint8_t *)described.ptr, described.len, sizeof(Described), compare_described, NULL);
      }
      if (described.len > limit) {
        described.len = limit;
      }
      ms_search_project_describe(&arena, &scan, described.ptr, described.len);
      if (json) {
        print_json(&arena, query, &described, project_total);
      } else if (described.len == 0) {
        (void)printf("No project or standard-library symbol like \"%.*s\". Try a shorter name, or run 'ms search' to list standard modules.\n",
                     (int)query.len, (const char *)query.ptr);
      } else {
        print_text(&arena, &described, project_total);
      }
    }
  }
  ms_names_free(&interned);
  ms_arena_free(&arena);
  return 0;
}
