// ms: allow_effect ffi
// The HTTP/2 session natives and constants. The session itself lives in C
// (src/runtime/std/h2_session.c); Manuscript holds a `Ptr[H2Session]` and sees plain
// rows.

export H2_EV_HEAD := 1
export H2_EV_DATA := 2
export H2_EV_END_STREAM := 3
export H2_EV_RST_STREAM := 4
export H2_EV_GOAWAY := 5
export H2_EV_WINDOW := 6
export H2_NO_ERROR := 0
export H2_INTERNAL_ERROR := 2
export H2_CANCEL := 8
