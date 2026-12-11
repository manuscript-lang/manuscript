// ms: allow_effect ffi

// Loading shared libraries on Linux and macOS: `dlopen`, `dlsym`, `dlclose` and
// `dlerror`. The Manuscript link step adds glibc's libdl; a `--static` musl program
// cannot load libraries and gets the loader's error.
import CChar, ConstPtr, Ptr, c_str from "@std/c.ms"
import DlHandle, DlSymbol from "@std/c/dl_types.ms"

extern fn dlopen(path ConstPtr[CChar]?, flags Int32) Ptr[DlHandle]?

extern fn dlsym(handle Ptr[DlHandle], name ConstPtr[CChar]) Ptr[DlSymbol]?

extern fn dlclose(handle Ptr[DlHandle]) Int32

extern fn dlerror() ConstPtr[CChar]?

// `RTLD_NOW`: resolve every symbol when the library loads, so a missing one fails here
// and not later inside a call. It has the same value on Linux and macOS.
RTLD_NOW Int32 := 2

// What the loader last said went wrong, or `fallback`.
fn last_error(fallback &String) String {
	text := dlerror()

	if text != null {
		message := text.decode_utf8()
		if message != null { return message }
	}

	return fallback.clone()
}

// Opens the library at `path`, or the running program itself when `path` is `null`.
export fn sys_open(path &String?) Ptr[DlHandle]! {
	if path == null {
		handle := dlopen(null, RTLD_NOW)
		if handle == null { return error(Error(last_error("dlopen failed"))) }

		return ok(handle)
	}

	name := c_str(path)?
	handle := dlopen(name.pointer(), RTLD_NOW)
	if handle == null { return error(Error(last_error(f"cannot open {path}"))) }

	return ok(handle)
}

// The address of `name` in `handle`.
export fn sys_symbol(handle Ptr[DlHandle], name &String) Ptr[DlSymbol]! {
	text := c_str(name)?
	address := dlsym(handle, text.pointer())
	if address == null { return error(Error(last_error(f"no symbol {name}"))) }

	return ok(address)
}

// Releases one reference to `handle`.
export fn sys_close(handle Ptr[DlHandle]) Void {
	void dlclose(handle)
}
