/* tooling/review.h: classifies what changed between a base and a head program and ranks it. */
#ifndef MS_TOOLING_REVIEW_H
#define MS_TOOLING_REVIEW_H

#include "tooling/facts.h"

typedef struct MsFinding {
  MsSpan id, tier, entity, location;
  MsSpans changes;
  MsSpans said; /* each change as a plain sentence for text reports; a line break separates was/now lines */
  size_t reach;
  int64_t score;
  MsSpans terms, evidence;
} MsFinding;
MS_AVEC(MsFindings, ms_findings, MsFinding)

typedef struct MsTouched {
  MsSpan file;
  const int64_t *lines; /* head lines a hunk adds or sits at a removal */
  size_t count;
  const int64_t *added; /* head lines the diff adds */
  size_t added_count;
  const int64_t *removed_at; /* for each removed line, the head line it sat before */
  MsSpans removed;           /* the removed lines' text */
} MsTouched;
MS_AVEC(MsTouchedList, ms_touched_list, MsTouched)

/* The changed-file information a diff review needs. */
typedef struct MsDiffInput {
  size_t files, sources;
  MsSpans added;        /* project-relative files that did not exist before */
  MsTouchedList touched; /* a file's changed head lines */
  size_t insertions, deletions;
  bool base_checked;
} MsDiffInput;

extern const char *const MS_TIER_CONTRACT, *const MS_TIER_EFFECT, *const MS_TIER_ERROR, *const MS_TIER_RESOURCE,
    *const MS_TIER_INTERNAL;

/* The finding whose new effect finding `i` only passes on (its sole change is a new effect that enters through that finding's
 * function), so reports can list it under that cause; SIZE_MAX when `i` stands on its own. */
size_t ms_review_cause(const MsFindings *findings, size_t i);

/* Classifies what changed between base and head, ranked: score, then tier, then id, with each cause followed by the changes
 * that only pass its new effect on. */
MsFindings ms_compare_facts(MsArena *arena, const MsFactModel *base, const MsFactModel *head, const MsDiffInput *input);

#endif
