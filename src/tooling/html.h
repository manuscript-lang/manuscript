/* tooling/html.h: the interactive page of `ms map --format html`: one self-contained HTML file that embeds the fact
 * model. */
#ifndef MS_TOOLING_HTML_H
#define MS_TOOLING_HTML_H

#include "tooling/facts.h"
#include "tooling/occurrence.h"
#include "tooling/review.h"

/* Appends the page. `changes` are a diff's findings (NULL for none): the page marks those entities and lists what
 * changed, and `touched` the changed lines it highlights in the source; `hints` give each identifier its checked type. */
void ms_html_page(MsArena *arena, const MsFactModel *model, const MsFindings *changes, const MsTouchedList *touched,
                  const MsTypeHints *hints, MsStrBuild *out);

#endif
