// ms: allow_effect ffi
// HTTP/2 server session: the calls the connection loop and the stream tasks make. The
// session is a C object (src/runtime/std/h2_session.c); this module builds the plain
// values it takes (response fields) and names its calls.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	HttpHeaders from "@std/net/http.ms",

	ms_h2_consume, ms_h2_events, ms_h2_finish, ms_h2_inbox_len, ms_h2_read, ms_h2_recv,
	ms_h2_session_free, ms_h2_session_new, ms_h2_submit_goaway, ms_h2_submit_head,
	ms_h2_submit_rst, ms_h2_take_fields, ms_h2_want_write, ms_h2_window_available,
	ms_h2_write_data from "@std/internal/abi/net.ms",
	H2Session, MsH2Event, MsH2Field from "@std/internal/abi/types.ms",
	header_ascii_lower_text from "@std/internal/http/headers.ms",
)

export fn h2_session_new(max_header_bytes Int) Ptr[H2Session]? {
	return ms_h2_session_new(max_header_bytes)
}

export fn h2_session_free(st Ptr[H2Session]?) Void {
	if st != null { ms_h2_session_free(st) }
}

export fn h2_recv(st Ptr[H2Session], hold data &Bytes) Int {
	return ms_h2_recv(st, data)
}

export fn h2_want_write(st Ptr[H2Session]) Bool {
	return ms_h2_want_write(st)
}

export fn h2_consume(st Ptr[H2Session], stream_id Int, n UInt) Void {
	ms_h2_consume(st, stream_id, n)
}

export fn h2_window_available(st Ptr[H2Session], stream_id Int) Int {
	return ms_h2_window_available(st, stream_id)
}

// The events since the last call, in order.
export fn h2_events(st Ptr[H2Session]) List[MsH2Event] {
	return ms_h2_events(st).get_or([])
}

// The request fields of the stream; empty when the stream is gone.
export fn h2_take_fields(st Ptr[H2Session], stream_id Int) List[MsH2Field] {
	return ms_h2_take_fields(st, stream_id).get_or([])
}

export fn h2_inbox_len(st Ptr[H2Session], stream_id Int) UInt {
	return ms_h2_inbox_len(st, stream_id)
}

// Up to `max` bytes of the stream's request body.
export fn h2_read(st Ptr[H2Session], stream_id Int, max UInt) Bytes {
	return ms_h2_read(st, stream_id, max)
}

// What the response head carries beyond the headers.
export type H2Head {
	status Int
	content_type, date String
	has_content_len Bool
	content_len UInt
	nosniff, has_body Bool
}

fn add_field(var fields &List[MsH2Field], name &String, value Bytes) Void {
	fields.append(MsH2Field(name: name.to_bytes(), value: value))
}

// Response fields in wire order.
fn head_fields(hdrs &HttpHeaders, head &H2Head) List[MsH2Field] {
	var fields List[MsH2Field] = []
	add_field(fields, ":status", f"{head.status}".to_bytes())
	if not head.content_type.is_empty() {
		add_field(fields, "content-type", head.content_type.to_bytes())
	}

	for name in hdrs.names() {
		lname := header_ascii_lower_text(name)
		for value in hdrs.get_all_bytes(name) or [] {
			add_field(fields, lname, value)
		}
	}

	if head.has_content_len {
		add_field(fields, "content-length", f"{head.content_len}".to_bytes())
	}
	if not head.date.is_empty() { add_field(fields, "date", head.date.to_bytes()) }
	if head.nosniff {
		add_field(fields, "x-content-type-options", "nosniff".to_bytes())
	}
	return fields
}

export fn h2_submit_head(
	st Ptr[H2Session], stream_id Int, hdrs &HttpHeaders, head &H2Head
) Bool {
	return ms_h2_submit_head(st, stream_id, head_fields(hdrs, head), head.has_body)
}

export fn h2_write_data(st Ptr[H2Session], stream_id Int, hold data &Bytes) Bool {
	return ms_h2_write_data(st, stream_id, data)
}

export fn h2_finish_out(st Ptr[H2Session], stream_id Int) Void {
	ms_h2_finish(st, stream_id)
}

export fn h2_submit_rst(st Ptr[H2Session], stream_id, err_code Int) Void {
	ms_h2_submit_rst(st, stream_id, err_code)
}

export fn h2_submit_goaway(st Ptr[H2Session], last_stream_id, err_code Int) Void {
	ms_h2_submit_goaway(st, last_stream_id, err_code)
}

// What the session reports about a stream, as the C session numbers it (1 to 6).
export enum H2EventKind {
	Head
	Data
	EndStream
	RstStream
	Goaway
	Window
}

// The event kind for the session's number, or null for one this side ignores.
export fn h2_event_kind(code Int) H2EventKind? {
	return match code {
		1 => H2EventKind.Head
		2 => H2EventKind.Data
		3 => H2EventKind.EndStream
		4 => H2EventKind.RstStream
		5 => H2EventKind.Goaway
		6 => H2EventKind.Window
		_ => null
	}
}

export H2_NO_ERROR := 0
export H2_INTERNAL_ERROR := 2
export H2_CANCEL := 8
