// ms: allow_effect ffi

// Loading shared libraries at run time: `dlopen` and `dlsym` on Linux and macOS,
// `LoadLibraryW` and `GetProcAddress` on Windows. A symbol comes back as a `CFn[F]`,
// called like any C function pointer, so the signature `F` is checked as every `CFn`
// is.
import (
	CFn, Ptr from "@std/c.ms",
	sys_close, sys_open, sys_symbol from "@std/c/dl_impl.ms",
	DlHandle from "@std/c/dl_types.ms",
)

// A loaded shared library. Single-owner and non-`Clonable`: closing it unloads the
// library, so a `CFn` taken from it must not be called after that.
export opaque type Library {
	// The loader's handle for this library.
	handle Ptr[DlHandle]
}

// The function named `name` in this library, as a C function pointer of signature `F`.
// The caller vouches for `F`: the loader knows a name, not a signature, so a wrong `F`
// is undefined as in C.
fn Library.symbol[F Callable](name &String) CFn[F]! {
	return ok(sys_symbol(self.handle, name)?.to_fn[F]())
}

// Unloads this library once every reference to it is gone.
fn move Library.close() Void! {
	sys_close(self.handle)
}

// Loads the shared library at `path`. A bare name such as `libm.so.6` is searched by
// the system loader; the error carries the loader's own message.
export fn open_library(path &String) Library! {
	return ok(Library(sys_open(path)?))
}

// The running program and the libraries it already loaded (`dlopen(NULL)`; the program
// itself on Windows).
export fn open_program() Library! {
	return ok(Library(sys_open(null)?))
}
