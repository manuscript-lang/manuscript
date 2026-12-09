/* runtime/core/pipe.h: Pipe[T], in-memory multi-writer single-reader value stream. */
#ifndef MS_RUNTIME_CORE_PIPE_H
#define MS_RUNTIME_CORE_PIPE_H

#include "base/desc.h"

enum { MS_PIPE_WRITTEN = 0, MS_PIPE_CLOSED = 1, MS_PIPE_FULL = 2 };

void ms_pipe_release_all(void);

#endif
