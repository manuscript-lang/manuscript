/* tooling/report.h: the review report, fixed templates filled with checker facts. */
#ifndef MS_TOOLING_REPORT_H
#define MS_TOOLING_REPORT_H

#include "tooling/facts.h"
#include "tooling/review.h"

enum { MS_REPORT_FORMAT = 2 };

typedef struct MsSection {
  MsSpan title;
  MsSpans headers;
  MsSpans cells; /* rows of headers.len cells, flat */
  MsSpans lines;
  size_t more;
  size_t wide;    /* 1 + a wide column that text tables print last, so it does not push the others right; 0 for none */
  bool json_only; /* text folds the section into the result line */
} MsSection;
MS_AVEC(MsSections, ms_sections, MsSection)

typedef struct MsReviewOptions {
  bool all;
  MsSpan effect;
} MsReviewOptions;

typedef struct MsReport {
  MsSpan mode, input, result;
  MsSections sections;
  MsSpan digest;
  MsFindings findings;
  bool has_base; /* diff mode: `base_checked` is present */
  bool base_checked;
  MsReviewOptions options;
  MsDiffInput diff; /* diff mode: the counts of the change */
} MsReport;

MsReport ms_project_report(MsArena *arena, const MsFactModel *head, MsReviewOptions options);

/* The report of a change: head facts, base facts and the input. */
MsReport ms_diff_report(MsArena *arena, const MsFactModel *base, const MsFactModel *head, const MsDiffInput *input,
                        MsReviewOptions options);

/* The text report people read, as plain text or Markdown; the digest is the SHA-256 of the plain text. */
void ms_report_text(MsArena *arena, const MsReport *report, bool markdown, MsStrBuild *out);

/* One finding as the text report prints it: name, kind of change, location, a sentence per change, and its callers' count. */
void ms_report_finding_text(MsArena *arena, MsStrBuild *out, const MsFinding *f, size_t number);
/* The change in one line, "In short: 1 change to what other modules see; 6 functions can now print.", or empty. */
MsSpan ms_review_gist(MsArena *arena, const MsFindings *findings);

/* One finding in full, or its JSON document. False leaves the reason in `error`. */
bool ms_review_explain(MsArena *arena, const MsFindings *findings, const MsFactModel *head, MsSpan selector, MsStrBuild *out,
                MsSpan *error);
bool ms_review_explain_json(MsArena *arena, const MsFindings *findings, const MsFactModel *head, MsSpan selector, MsStrBuild *out,
                     MsSpan *error);

/* `ascii`, `markdown` or `json`, ending in a newline. */
void ms_report_render(MsArena *arena, const MsReport *report, MsSpan format, MsStrBuild *out);

#endif
