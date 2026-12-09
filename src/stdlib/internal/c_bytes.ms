// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CMemory, ConstPtr, c_memory from "@std/c.ms",
	panic from "@std/core.ms",
)

// Copies `len` bytes starting at `src` into a fresh `Bytes` value.
// ms: effect ffi
export extern fn msrt_bytes_from_ptr(src ConstPtr[Void], len UInt) Bytes

// The first `count` bytes of `memory`, copied, as after a native call that filled
// only part of it. Faults when `count` exceeds the buffer.
export fn memory_prefix(memory CMemory[UInt8], count UInt) Bytes {
	if count > memory.length() {
		panic(
			f"memory_prefix: count {count} exceeds the buffer's {memory.length()} bytes"
		)
	}
	if count == 0 { return Bytes() }

	return msrt_bytes_from_ptr(memory.pointer(), count)
}

// A zeroed scratch buffer of `count` bytes for one native call; it frees itself at
// scope exit. Running out of memory faults, as any allocation does.
export fn scratch(count UInt) CMemory[UInt8] {
	if memory := c_memory[UInt8](count) { return memory }

	panic(f"scratch: out of memory for {count} bytes")
}
