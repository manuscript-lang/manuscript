// ms: allow_effect ffi

// The layouts of the Windows bindings, one line per type, in the form layout_windows.c
// prints.
import (
	Bytes from "@std/bytes.ms",
	c_align, c_memory, c_size from "@std/c.ms",
	FileTime from "@std/c/win32.ms",
)

// The byte offset of the first byte of `bytes` equal to `value`: the struct is written
// with distinct small values and read back as bytes.
fn offset_of(bytes Bytes, value Int) Int {
	for index in 0..bytes.length() {
		if bytes.get(index).to_int() == value { return index.to_int() or -1 }
	}
	return -1
}

export fn describe() String! {
	var memory = c_memory[FileTime](1)?
	memory.set(0, FileTime(low: 11, high: 22))

	bytes := memory.to_bytes()
	line := f"FileTime size={c_size[FileTime]()} align={c_align[FileTime]()} low={offset_of(bytes, 11)} high={offset_of(bytes, 22)}"
	memory.close()
	return ok(line)
}
