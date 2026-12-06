// conform: tags=types,diagnostics,tier-core
// conform: phase=check
// An extern that passes a C struct is a C function, so its other parameters and result are C types too.
extern type Span {
	start, end Int64
}

extern fn span_text(span Span, text String) Int32

extern fn span_of(text String) Span

export fn main() Int {
	return 0
}
// expect-error: MS3000 8:32 extern fn span_text passes a C struct by value, so it is a C function, and its parameter text has type String, which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C structs (extern types with fields)
// expect-error: MS3000 10:19 extern fn span_of passes a C struct by value, so it is a C function, and its parameter text has type String, which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C structs (extern types with fields)
