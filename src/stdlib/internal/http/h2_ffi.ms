// ms: allow_effect ffi
// The HTTP/2 session natives and constants. The session itself lives in C
// (src/runtime/std/h2_session.c); Manuscript holds a `Ptr[H2Session]` and sees plain
// rows.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	MsH2Event, MsH2Field from "@std/internal/abi.ms",
)

export H2_EV_HEAD := 1
export H2_EV_DATA := 2
export H2_EV_END_STREAM := 3
export H2_EV_RST_STREAM := 4
export H2_EV_GOAWAY := 5
export H2_EV_WINDOW := 6
export H2_NO_ERROR := 0
export H2_INTERNAL_ERROR := 2
export H2_CANCEL := 8

export extern type H2Session

export extern fn ms_h2_session_new(max_header_bytes Int) Ptr[H2Session]?

export extern fn ms_h2_session_free(session Ptr[H2Session]) Void

export extern fn ms_h2_recv(session Ptr[H2Session], data Bytes) Int

export extern fn ms_h2_events(session Ptr[H2Session]) List[MsH2Event]!

export extern fn ms_h2_take_fields(session Ptr[H2Session], stream Int) List[MsH2Field]!

export extern fn ms_h2_inbox_len(session Ptr[H2Session], stream Int) UInt

export extern fn ms_h2_read(session Ptr[H2Session], stream Int, max UInt) Bytes

export extern fn ms_h2_consume(session Ptr[H2Session], stream Int, n UInt) Void

export extern fn ms_h2_window_available(session Ptr[H2Session], stream Int) Int

export extern fn ms_h2_want_write(session Ptr[H2Session]) Bool

export extern fn ms_h2_submit_head(
	session Ptr[H2Session], stream Int, fields List[MsH2Field], has_body Bool
) Bool

export extern fn ms_h2_write_data(session Ptr[H2Session], stream Int, data Bytes) Bool

export extern fn ms_h2_finish(session Ptr[H2Session], stream Int) Void

export extern fn ms_h2_submit_rst(session Ptr[H2Session], stream, error Int) Void

export extern fn ms_h2_submit_goaway(
	session Ptr[H2Session], last_stream, error Int
) Void
