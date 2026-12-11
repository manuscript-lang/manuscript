// ms: allow_effect ffi

// Loading shared libraries on Windows: `LoadLibraryW`, `GetProcAddress`, `FreeLibrary`.
import (
	CChar, CLastError, ConstPtr, Ptr, c_str, c_wstr, pointer_to from "@std/c.ms",
	DlHandle, DlSymbol from "@std/c/dl_types.ms",
)

extern fn LoadLibraryW(path ConstPtr[UInt16]) CLastError[Ptr[DlHandle]?]

extern fn GetModuleHandleExW(
	flags UInt32, name ConstPtr[UInt16]?, out Ptr[Ptr[DlHandle]?]
) Int32

extern fn GetProcAddress(
	handle Ptr[DlHandle], name ConstPtr[CChar]
) CLastError[Ptr[DlSymbol]?]

extern fn FreeLibrary(handle Ptr[DlHandle]) Int32

// Opens the library at `path`, or the running program itself when `path` is `null`.
export fn sys_open(path &String?) Ptr[DlHandle]! {
	if path == null {
		// Flag 0 takes a reference, so `sys_close` balances it.
		var handle Ptr[DlHandle]? = null
		status := GetModuleHandleExW(0, null, pointer_to(handle))
		program := handle
		if status == 0 or program == null {
			return error(Error("cannot open the running program"))
		}

		return ok(program)
	}

	name := c_wstr(path)?
	result := LoadLibraryW(name.pointer())
	handle := result.value
	if handle == null {
		return error(Error(f"cannot open {path} (error {result.code})"))
	}

	return ok(handle)
}

// The address of `name` in `handle`.
export fn sys_symbol(handle Ptr[DlHandle], name &String) Ptr[DlSymbol]! {
	text := c_str(name)?
	result := GetProcAddress(handle, text.pointer())
	address := result.value
	if address == null {
		return error(Error(f"no symbol {name} (error {result.code})"))
	}

	return ok(address)
}

// Releases one reference to `handle`.
export fn sys_close(handle Ptr[DlHandle]) Void {
	void FreeLibrary(handle)
}
