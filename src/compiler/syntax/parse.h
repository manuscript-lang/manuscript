/* syntax/parse.h: the parser. */
#ifndef MS_SYNTAX_PARSE_H
#define MS_SYNTAX_PARSE_H

#include "compiler/syntax/ast.h"
#include "compiler/syntax/lex.h"

enum { MS_MAX_NESTING = 1000, MS_MAX_CHAIN = 10000 };

#define MS_INDEX_SET "[]="

bool ms_parse(MsArena *arena, MsNames *names, MsSpan source, MsModule *module, MsDiag *diag);
/* ms_parse for a source `ms_lex` already lexed into `arena`, so a caller that needs both lexes once. */
bool ms_parse_lexed(MsArena *arena, MsNames *names, const MsLexed *lexed, MsModule *module, MsDiag *diag);
bool ms_parse_imports_only(MsArena *arena, MsNames *names, MsSpan source, MsModule *module);
bool ms_parse_bodies(MsArena *arena, MsNames *names, MsSpan source, const MsBodyRange *lazy, size_t nlazy,
                     MsBodyRange **log, size_t *nlog, MsModule *module, MsDiag *diag);
bool ms_parse_body(MsArena *arena, MsNames *names, MsSpan source, MsBodyRange range, MsStmts *out, MsDiag *diag);
/* A parser for a source `ms_parse` rejects: fills `module` with the declarations that do parse and lists every problem
 * in `*diags`. The tools pass `ms_parse_partial` (tooling/partial.h) to the project loader. */
typedef bool (*MsParsePartialFn)(MsArena *arena, MsNames *names, MsSpan source, MsModule *module, MsDiag **diags,
                                 size_t *ndiags);

#endif
