/* runtime/core/pipe.h: Pipe[T], in-memory multi-writer single-reader value stream. */
#ifndef MS_RUNTIME_CORE_PIPE_H
#define MS_RUNTIME_CORE_PIPE_H

#include "base/desc.h"

enum { MS_PIPE_WRITTEN = 0, MS_PIPE_CLOSED = 1, MS_PIPE_FULL = 2 };

int64_t msrt_pipe_new(int64_t capacity);
void msrt_pipe_add_writer(int64_t pipe);
int64_t msrt_pipe_write(int64_t pipe, uint8_t *value, const MsTypeDesc *desc);
int64_t msrt_pipe_read(int64_t pipe);
/* ms-sig: msrt_pipe_try(pipe: i64, d: ValueDesc, out: *mut u8) -> u8 */
uint8_t msrt_pipe_try(int64_t pipe, const MsTypeDesc *desc, uint8_t *out);
int64_t msrt_pipe_ended(int64_t pipe);
int64_t msrt_pipe_brief_wait(int64_t pipe);
int64_t msrt_pipe_flush(int64_t pipe);
void msrt_pipe_close_writer(int64_t pipe);
void msrt_pipe_close_reader(int64_t pipe);
void ms_pipe_release_all(void);

#endif
