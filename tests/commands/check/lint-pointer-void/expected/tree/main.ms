import (
	ConstPtr, Ptr from "@std/c.ms",
)

extern type TlsCtx

// A Ptr[Void] in a comment or "Ptr[Void]" in text is not a type.
extern fn tls_open() Ptr[Void]?
extern fn tls_read(ctx ConstPtr[Void], n Int) Int
extern fn tls_good(ctx Ptr[TlsCtx]) Int

fn main() Void {
    text := "Ptr[Void]"
    print(text)
}

// ms: allow MSL143 malloc returns memory with no C type
extern fn raw_alloc(n Int) Ptr[Void]?
