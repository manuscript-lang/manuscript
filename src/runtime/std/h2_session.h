/* runtime/std/h2_session.h: the HTTP/2 session of the server, the one owner of nghttp2 state. */
#ifndef MS_RUNTIME_STD_H2_SESSION_H
#define MS_RUNTIME_STD_H2_SESSION_H

#include <stdbool.h>

typedef struct H2Session H2Session;

/* Whether the session has output to send; takes the session lock, so any thread may ask. */
bool ms_h2_want_write(H2Session *session);
/* Frees the session and everything queued on it. */
void ms_h2_session_free(H2Session *session);

#endif
