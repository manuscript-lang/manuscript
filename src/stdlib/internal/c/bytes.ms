// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CChar, CInt, CMemory, ConstPtr, Ptr, c_memory, c_str from "@std/c.ms",
	panic from "@std/core.ms",
)

extern type CFile

extern fn fopen(path, mode ConstPtr[CChar]) Ptr[CFile]?

// ms: allow MSL143 fread fills memory of any C type
extern fn fread(ptr Ptr[Void], size, nmemb UInt, stream Ptr[CFile]) UInt

extern fn ferror(stream Ptr[CFile]) CInt

extern fn fclose(stream Ptr[CFile]) CInt

type CFileGuard {
	file Ptr[CFile]
}

fn move CFileGuard.close() Void! {
	void fclose(self.file)
}

// Copies `len` bytes starting at `src` into a fresh `Bytes` value.
// ms: effect ffi
export extern fn msrt_bytes_from_ptr[T](src ConstPtr[T], len UInt) Bytes

// A `count`-byte list with unspecified contents; `list_ptr` hands the buffer to a plain
// C function to fill in place, and the caller truncates it to the bytes C wrote before
// anything reads it.
// ms: effect ffi
export extern fn msrt_bytes_buffer(count UInt) List[UInt8]

// A buffer a native hands over (abi/buf.h): `ptr` is the address of `cap` bytes of
// runtime memory with `len` in use.
export type RawBuf {
	ptr, len, cap UInt
}

// Adopts a native's buffer as `Bytes` without a copy; the native keeps no claim on it.
// ms: effect ffi
export extern fn msrt_bytes_adopt(ptr, len, cap UInt) Bytes

// The list's buffer as `Bytes`, taken without a copy.
// ms: effect ffi
export extern fn msrt_list_into_bytes(move list List[UInt8]) Bytes

// The first `count` bytes of `memory`, copied, as after a native call that filled
// only part of it. Faults when `count` exceeds the buffer.
export fn memory_prefix(memory &CMemory[UInt8], count UInt) Bytes {
	if count > memory.length() {
		panic(
			f"memory_prefix: count {count} exceeds the buffer's {memory.length()} bytes"
		)
	}
	if count == 0 { return Bytes() }

	return msrt_bytes_from_ptr(memory.pointer().as_const(), count)
}

// A zeroed scratch buffer of `count` bytes for one native call; it frees itself at
// scope exit. Running out of memory faults, as any allocation does.
export fn scratch(count UInt) CMemory[UInt8] {
	if memory := c_memory[UInt8](count) { return memory }

	panic(f"scratch: out of memory for {count} bytes")
}

// The whole file at `path` read through C stdio, for system files read before the
// runtime's own I/O is wanted. Empty when the file is missing or a read fails.
export fn c_read_file(path &String) Bytes {
	if name := c_str(path) {
		if mode := c_str("rb") {
			file := fopen(name.pointer(), mode.pointer())
			if file != null { return read_stream(CFileGuard(file: file)) }
		}
	}

	return Bytes()
}

fn read_stream(guard &CFileGuard) Bytes {
	buf := scratch(4096)
	var out = BytesBuilder()

	while true {
		got := fread(buf.pointer(), 1, buf.length(), guard.file)
		if got > 0 {
			out.append_bytes(msrt_bytes_from_ptr(buf.pointer().as_const(), got))
		}
		if got < buf.length() { break }
	}

	if ferror(guard.file).to_int() != 0 { return Bytes() }

	return out.build()
}

// Whether the parse that moved `end` from `start` consumed exactly `len` bytes.
export fn consumed_all(start ConstPtr[UInt8], end ConstPtr[UInt8]?, len Int) Bool {
	return end != null and ((end.address() - start.address()).to_int() or -1) == len
}
