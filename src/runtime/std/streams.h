/* runtime/std/streams.h: descriptor stream table for @std/io and subprocess pipes. */
#ifndef MS_RUNTIME_STD_STREAMS_H
#define MS_RUNTIME_STD_STREAMS_H

#include "base/list.h"
#include "base/string.h"

enum { MS_STREAMS_READS = 1, MS_STREAMS_WRITES = 2, MS_STREAMS_OWNS = 4, MS_STREAMS_NONBLOCK = 8 };

int64_t msrt_streams_open(int64_t fd, int64_t flags);
int64_t msrt_streams_read(int64_t stream);
int64_t msrt_streams_write(int64_t stream, const MsList *data);
int64_t msrt_streams_flush(int64_t stream);
int64_t msrt_streams_buffered(int64_t stream);
void msrt_streams_error(int64_t stream, MsString *out);
void msrt_streams_close(int64_t stream);
void ms_streams_release_all(void);

#endif
