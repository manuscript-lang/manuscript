// ms: allow_effect ffi
// The HTTP/2 session natives and constants. The session itself lives in C
// (src/runtime/std/h2_session.c); Manuscript holds a `Ptr[H2Session]` and sees plain
// rows.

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
