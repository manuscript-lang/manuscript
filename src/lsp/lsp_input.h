/* lsp/lsp_input.h: the language server's input read on its own thread, so a `$/cancelRequest` is seen while an earlier
 * request is still being answered and consecutive `textDocument/didChange` messages can be told apart from other work. */
#ifndef MS_CLI_LSP_INPUT_H
#define MS_CLI_LSP_INPUT_H

#include <stdio.h>

#include "lsp/lsp_internal.h"

typedef struct LspInput LspInput;
typedef struct LspReader LspReader;

/* A queue with no reader yet. */
LspInput *lsp_input_create(void);

/* Starts a thread that reads frames from `file` into the queue, each tagged with `source`. With `track`, a
 * `$/cancelRequest` is taken out of the stream and request ids are remembered; without it every frame is queued as is.
 * Reading ends with one end-of-input or failure frame. NULL when the thread cannot start. */
LspReader *lsp_input_attach_handle(LspInput *input, FILE *file, int source, bool track);
bool lsp_input_attach(LspInput *input, FILE *file, int source, bool track);

/* Waits for a reader thread started by `lsp_input_attach_handle` to exit and frees it. */
void lsp_input_join(LspReader *reader);

/* The queue of the session's own standard input. NULL when the thread cannot start. */
LspInput *lsp_input_start(FILE *file);

/* Waits for the next frame and replaces `body` with it. A failure names its cause in `error` (static text). `source`
 * may be NULL. */
LspFrameStatus lsp_input_next(LspInput *input, MsStrBuild *body, const char **error, int *source);

/* Whether the next frame already waiting is a `textDocument/didChange` notification or a completion request: the
 * diagnostics of an edit wait behind the first (a later edit supersedes them) and behind the second (the person is
 * typing and wants the list first). */
bool lsp_input_next_defers_publish(LspInput *input);

/* Whether the client canceled the request with this id (a JSON number as written, or a string's decoded text). */
bool lsp_input_canceled(LspInput *input, bool is_string, MsSpan id);

/* Forgets a finished request. */
void lsp_input_done(LspInput *input, bool is_string, MsSpan id);

/* Ends the process without the C library's exit handling: a reader thread blocked in `fread` holds its stream's lock, which
 * would stop `exit` from flushing the streams. Flushes the output first. */
_Noreturn void lsp_input_exit(int status);


#include "lsp/lsp_analysis.h"
#include "tooling/json_value.h"

/* The member `key` of an object when it has the kind `kind`, else NULL. */
const MsJson *lsp_json_member(const MsJson *object, const char *key, MsJsonKind kind);
bool lsp_json_position(const MsJson *value, LspPosition *position);

/* Stores an opened document, or applies a change transaction to an open one. */
bool lsp_sync_change(LspDocList *docs, bool open, const MsJson *params);

#endif
