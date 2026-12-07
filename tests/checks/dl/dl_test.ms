// ms: allow_effect ffi

import (
	CChar,
	CFn,
	CInt,
	CSize,
	ConstPtr,
	Ptr,
	c_fn,
	c_memory,
	c_str,
	pointer_to from "@std/c.ms",
	Library, open_library, open_program from "@std/c/dl.ms",
	Os, os from "@std/os/system.ms",
	expect_contains, expect_equal, expect_error, expect_true from "@std/test/test.ms",
)

type Compare = CFn[fn(ConstPtr[CInt], ConstPtr[CInt]) CInt]
type Sort = fn(Ptr[CInt], CSize, CSize, Compare) Void

// A system library with `cos`, `strlen` and `qsort`'s company, by the name the host's
// loader knows.
fn math_library() String {
	host := os()
	if host == Os.Windows { return "ucrtbase.dll" }
	if host == Os.Macos { return "libSystem.B.dylib" }

	return "libm.so.6"
}

fn ascending(a, b ConstPtr[CInt]) CInt {
	if a.read() < b.read() { return -1 }
	if a.read() > b.read() { return 1 }

	return 0
}

test "a symbol is called through its C signature" {
	lib := open_library(math_library())?
	cos := lib.symbol[fn(Float64) Float64]("cos")?
	expect_true(cos(0.0) == 1.0)?

	pow := lib.symbol[fn(Float64, Float64) Float64]("pow")?
	expect_true(pow(2.0, 10.0) == 1024.0)?
}

test "C writes through a pointer argument of a looked-up function" {
	lib := open_library(math_library())?
	frexp := lib.symbol[fn(Float64, Ptr[CInt]) Float64]("frexp")?
	var exponent CInt = 0
	expect_true(frexp(8.0, pointer_to(exponent)) == 0.5)?
	expect_equal(exponent, 4)?
}

test "the running program is a library" {
	if os() == Os.Windows {
		// An executable exports no C library symbols there; kernel32 stands in for it.
		kernel32 := open_library("kernel32.dll")?
		pid := kernel32.symbol[fn() UInt32]("GetCurrentProcessId")?
		expect_true(pid() > 0)?

		_program := open_program()?
		return ok(void)
	}

	lib := open_program()?
	strlen := lib.symbol[fn(ConstPtr[CChar]) CSize]("strlen")?
	text := c_str("manuscript")?
	expect_equal(strlen(text.pointer()), 10)?
}

test "a looked-up function takes a Manuscript callback" {
	lib := open_library(math_library())?
	qsort := lib.symbol[Sort]("qsort")?
	var mem = c_memory[CInt](3)?
	mem.set(0, 3)
	mem.set(1, 1)
	mem.set(2, 2)
	qsort(mem.pointer(), 3, 4, c_fn(ascending))
	expect_equal(mem.get(0), 1)?
	expect_equal(mem.get(2), 3)?
}

test "a missing symbol is an error that names it" {
	lib := open_library(math_library())?
	failure := expect_error(lib.symbol[fn() Void]("no_such_symbol_in_any_library"))?
	expect_contains(failure.message, "no_such_symbol_in_any_library")?
}

test "a missing library is an error" {
	failure := expect_error(open_library("libno_such_library_anywhere.so"))?
	expect_true(failure.message.length() > 0)?
}

test "a name with a NUL byte is rejected" {
	lib := open_program()?
	_failure := expect_error(lib.symbol[fn() Void]("a\u{0}b"))?
}
