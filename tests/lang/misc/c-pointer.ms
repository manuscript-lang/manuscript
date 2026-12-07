// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi
import (
	Bytes from "@std/bytes.ms",
	ConstPtr, Ptr, bytes_ptr, const_pointer_to, list_ptr, pointer_to from "@std/c.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

// A C `FILE`: only C knows its layout, so the program holds it behind a `Ptr`.
extern type CFile

extern type Pair32 {
	a Int32
	b Int32
}

extern fn tmpfile() Ptr[CFile]?

extern fn fputc(value Int32, file Ptr[CFile]) Int32

extern fn fclose(file Ptr[CFile]) Int32

extern fn calloc(count, size UInt64) Ptr[Int32]?

extern fn malloc(size UInt64) Ptr[Void]?

extern fn free(memory Ptr[Void]?) Void

extern fn memset(memory Ptr[Void], value Int32, size UInt64) Ptr[Void]?

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], size UInt64) Ptr[Void]?

extern fn memcmp(a, b ConstPtr[Void], size UInt64) Int32

type Holder {
	file Ptr[CFile]
}

test "a nullable C handle behind a Ptr narrows and is never freed by Manuscript" {
	file := tmpfile()
	expect_true(file != null)?

	if file != null {
		copy := file
		expect_true(copy == file)?
		expect_true(file.as_const() == copy.as_const())?

		held := Holder(file)
		expect_equal(fputc(65, held.file), 65)?
		expect_equal(fclose(file), 0)?
	}

	none Ptr[CFile]? := null
	expect_true(none == null)?
}

test "Ptr and ConstPtr read, write, and at" {
	numbers := calloc(4, 4)
	expect_true(numbers != null)?

	if numbers != null {
		for index in 0..4 {
			numbers.at(index).write((index * 10 - 15).to_int32() or 0)
		}

		var sum = 0
		ro := numbers.as_const()
		for index in 0..4 {
			sum += ro.at(index).read().to_int()
		}
		expect_equal(sum, 0)?
		expect_equal(ro.at(3).read(), 15)?
		expect_equal(ro.at(3).at(-2).read(), -5)?
		expect_equal(ro.at(2).address() - ro.address(), 8)?
		free(numbers)
	}
}

test "Ptr reads and writes Float32 and C structs" {
	raw := malloc(16)
	expect_true(raw != null)?

	if raw != null {
		floats Ptr[Float32] := raw
		floats.write(1.25)
		floats.at(1).write(-2.5)
		expect_equal(floats.read(), 1.25)?
		expect_equal(floats.at(1).read(), -2.5)?
		expect_equal(floats.at(1).at(-1).read(), 1.25)?

		// C struct read/write/at through Ptr.
		pairs Ptr[Pair32] := raw
		pairs.write(Pair32(10, -20))
		pairs.at(1).write(Pair32(30, 40))

		p0 := pairs.read()
		p1 := pairs.as_const().at(1).read()
		expect_equal(p0.a, 10)?
		expect_equal(p0.b, -20)?
		expect_equal(p1.a, 30)?
		expect_equal(p1.b, 40)?
		free(raw)
	}
}

test "pointer_to, const_pointer_to, bytes_ptr, and list_ptr cross C cleanly" {
	// pointer_to writes back into a scalar var, including Bool normalization.
	var flag = false
	void memset(pointer_to(flag), 2, 1)
	expect_true(flag)?

	// const_pointer_to + pointer_to on C structs.
	src_pair := Pair32(7, -9)
	var dst_pair = Pair32(0, 0)
	void memcpy(pointer_to(dst_pair), const_pointer_to(src_pair), 8)
	expect_equal(dst_pair.a, 7)?
	expect_equal(dst_pair.b, -9)?

	// bytes_ptr + list_ptr with offset chaining and empty-buffer non-null sentinel.
	data := Bytes([1, 2, 3, 4, 5])
	var out List[UInt8] = [0, 0, 0, 0, 0]
	void memcpy(list_ptr(out), bytes_ptr(data), 5)
	expect_equal(out, [1, 2, 3, 4, 5])?
	expect_equal(memcmp(bytes_ptr(data).at(2), list_ptr(out).at(2).as_const(), 3), 0)?

	empty_bytes := Bytes([])
	var empty_list List[UInt8] = []
	expect_equal(memcmp(bytes_ptr(empty_bytes), list_ptr(empty_list).as_const(), 0), 0)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
