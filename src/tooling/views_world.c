/* The world view: what the program does outside itself (files, the network, other programs, the terminal, the clock),
 * grouped by what it touches, with the functions that do each thing themselves rather than through a callee. */
#include "tooling/views_private.h"

/* The documented effect families (`std.<family>.<verb>`), in the order the view lists them. */
static const struct {
  const char *family, *title;
} FAMILIES[] = {
    {"fs", "Files"},       {"net", "Network"},     {"process", "Other programs"}, {"console", "Terminal"},
    {"env", "Environment"}, {"clock", "Clock"},    {"random", "Randomness"},      {"system", "Host machine"},
};

static const struct {
  const char *verb, *said;
} VERBS[] = {
    {"read", "reads"},       {"write", "writes"},     {"delete", "deletes"}, {"run", "runs"},
    {"connect", "connects"}, {"listen", "listens"},   {"sleep", "waits"},    {"signal", "signals"},
};

/* `std.fs.read` splits into family `fs` and verb `read`; false for a name outside `std.<family>.<verb>`. */
static bool split_effect(MsSpan effect, MsSpan *family, MsSpan *verb) {
  if (!ms_span_starts_with_text(effect, "std.")) {
    return false;
  }
  const MsSpan rest = ms_span_of(effect.ptr + 4, effect.len - 4);
  size_t dot = 0;
  if (!ms_span_find(rest, text("."), &dot) || dot == 0 || dot + 1 >= rest.len) {
    return false;
  }
  *family = ms_span_of(rest.ptr, dot);
  *verb = ms_span_of(rest.ptr + dot + 1, rest.len - dot - 1);
  return true;
}

static MsSpan verb_said(MsSpan verb) {
  for (size_t i = 0; i < sizeof VERBS / sizeof VERBS[0]; i++) {
    if (is(verb, VERBS[i].verb)) {
      return text(VERBS[i].said);
    }
  }
  return verb;
}

/* The functions the view covers: everything callable, or what `start` reaches through calls. */
static void pool_of(MsArena *arena, const MsFactModel *model, const MsFact *start, MsSpans *pool) {
  if (start == NULL) {
    for (size_t i = 0; i < model->entities.len; i++) {
      const MsFact *f = &model->entities.ptr[i];
      if (one_of(f->kind, "fn", "method", NULL)) {
        ms_spans_push(arena, pool, f->key);
      }
    }
    return;
  }
  ms_spans_push(arena, pool, start->key);
  for (size_t next = 0; next < pool->len; next++) {
    const MsFact *f = ms_views_fact_of(model, pool->ptr[next]);
    for (size_t i = 0; f != NULL && i < f->calls.len; i++) {
      if (!ms_spans_contains(pool, f->calls.ptr[i])) {
        ms_spans_push(arena, pool, f->calls.ptr[i]);
      }
    }
  }
}

bool ms_views_world(MsArena *arena, const MsFactModel *model, MsSpan entity, MsViewNode **out, MsSpan *error) {
  const MsFact *start = NULL;
  if (entity.len > 0 && (start = ms_find_entity(arena, model, entity, error)) == NULL) {
    return false;
  }
  MsSpans pool = {0};
  pool_of(arena, model, start, &pool);
  MsViewNode *root = ms_view_node(arena, text("WORLD VIEW"));
  for (size_t g = 0; g < sizeof FAMILIES / sizeof FAMILIES[0]; g++) {
    MsSpans verbs = {0};
    MsSpans names[sizeof VERBS / sizeof VERBS[0] + 8] = {{0}};
    for (size_t p = 0; p < pool.len; p++) {
      const MsFact *f = ms_views_fact_of(model, pool.ptr[p]);
      for (size_t e = 0; f != NULL && e < f->effects.len; e++) {
        MsSpan family = {0}, verb = {0};
        if (!split_effect(f->effects.ptr[e], &family, &verb) || !is(family, FAMILIES[g].family) ||
            !ms_effect_is_own(model, f, f->effects.ptr[e])) {
          continue;
        }
        const MsSpan said = verb_said(verb);
        size_t v = 0;
        while (v < verbs.len && !ms_span_equal(verbs.ptr[v], said)) {
          v++;
        }
        if (v == verbs.len) {
          if (v >= sizeof names / sizeof names[0]) {
            continue;
          }
          ms_spans_push(arena, &verbs, said);
        }
        if (!ms_spans_contains(&names[v], f->name)) {
          ms_spans_push(arena, &names[v], f->name);
        }
      }
    }
    if (verbs.len == 0) {
      continue;
    }
    MsViewNode *group = ms_view_node(arena, text(FAMILIES[g].title));
    group->kind = text("world");
    ms_view_nodes_push(arena, &root->kids, group);
    for (size_t v = 0; v < verbs.len; v++) {
      const MsSpan pad = ms_span_of((const uint8_t *)"        ", verbs.ptr[v].len < 8 ? 8 - verbs.ptr[v].len : 0);
      MsViewNode *line = ms_view_node(
          arena, ms_message_format(arena, "%S%S %S", verbs.ptr[v], pad, ms_spans_joined(arena, &names[v], ", ")));
      line->kind = text("world");
      ms_view_nodes_push(arena, &group->kids, line);
    }
  }
  if (root->kids.len == 0) {
    ms_view_nodes_push(arena, &root->kids,
                       ms_view_node(arena, text("nothing: these functions only compute, touching no files, network, "
                                                "programs, terminal or clock")));
  }
  *out = root;
  return true;
}
