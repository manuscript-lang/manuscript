/* compiler/own/unused.c: bindings that are never read (see unused.h). */
#include "compiler/own/unused.h"

#include "compiler/check/names.h"
#include "compiler/check/scope_walk.h"

typedef struct Candidate {
  MsName name;
  MsPos pos;
  int64_t reads;
  bool fed; /* read only to compute its own next value */
  uint32_t open_feed; /* plus one: the innermost assignment to it whose value is still being walked, else zero */
} Candidate;

MS_LIST_DEFINE(CandidateList, candidate_list, Candidate)
MS_MAP_DEFINE(OffsetMap, offset_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

/* An assignment to a binding, up to the end of its value: reads of the binding inside only feed it. */
typedef struct Feed {
  uint32_t end;
  uint32_t below; /* plus one: the assignment to the same binding this one is nested in, else zero */
} Feed;

MS_LIST_DEFINE(FeedList, feed_list, Feed)

/* The literal text of a plain (not f) string, which a writer may expect to interpolate. */
typedef struct Plain {
  MsSpan lit;
  MsPos pos;
} Plain;

MS_LIST_DEFINE(PlainList, plain_list, Plain)

typedef struct Unused {
  MsCheckProgram *program;
  uint32_t module;
  CandidateList candidates;
  OffsetMap by_offset; /* declaration offset -> candidate index */
  FeedList feeds;
  PlainList plains;
} Unused;

static bool is_exempt(const Unused *pass, const MsBinding *binding) {
  const MsSpan text = ms_names_span(pass->program->names, binding->name);
  if (text.len != 0 && text.ptr[0] == '_') {
    return true;
  }
  if (binding->origin == MS_BIND_NARROWED && binding->mutable_) {
    return true;
  }
  /* A payload name that shadows a declaration is explained by a lint, not reported here. */
  return binding->origin == MS_BIND_PAYLOAD &&
         (ms_scope_has(&pass->program->modules.ptr[pass->module].scope, binding->name) ||
          ms_check_is_case_name(pass->program, binding->name));
}

static void declared(void *context, const MsBinding *binding, const MsBindingList *scope) {
  (void)scope;
  Unused *pass = context;
  if (binding->origin == MS_BIND_OTHER || is_exempt(pass, binding)) {
    return;
  }
  offset_map_put(&pass->by_offset, binding->decl.offset, (uint32_t)pass->candidates.len);
  candidate_list_push(&pass->candidates, (Candidate){.name = binding->name, .pos = binding->decl});
}

static Candidate *candidate_of(Unused *pass, const MsBinding *binding) {
  const uint32_t *found = offset_map_get(&pass->by_offset, binding->decl.offset);
  if (found == NULL) {
    return NULL;
  }
  return &pass->candidates.ptr[*found];
}

static void read_name(void *context, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Unused *pass = context;
  const MsBinding *binding = ms_scope_lookup(scope, expr->u.sym);
  Candidate *candidate = binding == NULL ? NULL : candidate_of(pass, binding);
  if (candidate == NULL) {
    return;
  }
  /* The walk reads names in source order, so an assignment that ended before this read can never hold a later one:
   * drop those, and what is left encloses the read. This keeps a read O(1) however many assignments precede it. */
  while (candidate->open_feed != 0 && pass->feeds.ptr[candidate->open_feed - 1].end <= expr->pos.offset) {
    candidate->open_feed = pass->feeds.ptr[candidate->open_feed - 1].below;
  }
  if (candidate->open_feed != 0) {
    candidate->fed = true;
    return;
  }
  candidate->reads++;
}

static void assign_name(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Unused *pass = context;
  const MsBinding *binding = ms_scope_lookup(scope, stmt->u.assign.name);
  Candidate *candidate = binding == NULL ? NULL : candidate_of(pass, binding);
  if (candidate != NULL) {
    feed_list_push(&pass->feeds, (Feed){.end = stmt->u.assign.value->end.offset,
                                        .below = candidate->open_feed});
    candidate->open_feed = (uint32_t)pass->feeds.len;
  }
}

static void text(void *context, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  (void)scope;
  (void)site;
  Unused *pass = context;
  const MsSpan source = pass->program->modules.ptr[pass->module].source;
  if (expr->kind != MS_E_TEXT || expr->pos.offset >= source.len || source.ptr[expr->pos.offset] != '"') {
    return;
  }
  for (uint32_t at = 0; at < expr->u.text.len; at++) {
    plain_list_push(&pass->plains, (Plain){.lit = expr->u.text.ptr[at].lit, .pos = expr->pos});
  }
}

/* The first plain string after the declaration whose text holds `{name}`, or NULL. */
static const Plain *plain_mention(const Unused *pass, const Candidate *candidate) {
  const MsSpan name = ms_names_span(pass->program->names, candidate->name);
  for (size_t index = 0; index < pass->plains.len; index++) {
    const Plain *plain = &pass->plains.ptr[index];
    for (size_t at = 0; plain->pos.offset > candidate->pos.offset && at + name.len + 2 <= plain->lit.len; at++) {
      if (plain->lit.ptr[at] == '{' && plain->lit.ptr[at + name.len + 1] == '}' &&
          ms_span_equal(ms_span_of(plain->lit.ptr + at + 1, name.len), name)) {
        return plain;
      }
    }
  }
  return NULL;
}

static void report(Unused *pass, const Candidate *candidate) {
  const MsSpan name = ms_names_span(pass->program->names, candidate->name);
  const Plain *plain = plain_mention(pass, candidate);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "local binding ");
  ms_strbuild_append(&text, name);
  if (plain != NULL) {
    ms_strbuild_printf(&text, " is never read: the string on line %u writes {", plain->pos.line);
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, "} as text, but only an f\"...\" string interpolates");
  } else if (candidate->fed) {
    ms_strbuild_append_text(&text, " is never read: it is only read to compute its own next value, so nothing observes it; "
                                   "remove it, use it elsewhere, or name it with a leading '_' to ignore it");
  } else {
    ms_strbuild_append_text(&text, " is never read; remove it, use it, or name it with a leading '_' to ignore it");
  }
  ms_check_report(pass->program, pass->module, candidate->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void check_module(MsCheckProgram *program, uint32_t module) {
  Unused pass = {.program = program, .module = module};
  const MsScopeVisitor visitor = {.context = &pass, .declared = declared, .expr = text, .name = read_name, .assign = assign_name};
  ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
  for (size_t index = 0; index < pass.candidates.len; index++) {
    if (pass.candidates.ptr[index].reads == 0) {
      report(&pass, &pass.candidates.ptr[index]);
    }
  }
  candidate_list_free(&pass.candidates);
  offset_map_free(&pass.by_offset);
  feed_list_free(&pass.feeds);
  plain_list_free(&pass.plains);
}

void ms_own_unused(MsCheckProgram *program) {
  if (program->diagnostics.len != 0) {
    return;
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    if (!ms_check_is_user_module(program, module)) {
      continue;
    }
    check_module(program, module);
  }
}
