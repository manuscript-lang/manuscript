// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi
import (
	Bytes from "@std/bytes.ms",
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_memory,
	const_pointer_to,
	list_ptr,
	pointer_to from "@std/c.ms",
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

test "ConstPtr reads one element and copies a counted run" {
	numbers := calloc(4, 4)
	expect_true(numbers != null)?

	if numbers != null {
		var src List[Int32] = [-15, -5, 5, 15]
		void memcpy(numbers, list_ptr(src), 16)

		ro := numbers.as_const()
		expect_equal(ro.read(), -15)?
		expect_equal(ro.copy(4), src)?
		expect_equal(ro.copy(0).length(), 0)?
		expect_equal(memcmp(ro, list_ptr(src).as_const(), 8), 0)?
		free(numbers)
	}
}

test "CMemory holds Float32 and C structs" {
	var floats = c_memory[Float32](2)?
	floats.set(0, 1.25)
	floats.set(1, -2.5)
	expect_equal(floats.get(0), 1.25)?
	expect_equal(floats.get(1), -2.5)?

	var pairs = c_memory[Pair32](2)?
	pairs.set(0, Pair32(10, -20))
	pairs.set(1, Pair32(30, 40))

	p0 := pairs.get(0)
	p1 := pairs.get(1)
	expect_equal(p0.a, 10)?
	expect_equal(p0.b, -20)?
	expect_equal(p1.a, 30)?
	expect_equal(p1.b, 40)?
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

	// bytes_ptr + list_ptr, an offset through a Bytes view, and the empty-buffer
	// non-null sentinel.
	data := Bytes([1, 2, 3, 4, 5])
	var out List[UInt8] = [0, 0, 0, 0, 0]
	void memcpy(list_ptr(out), bytes_ptr(data), 5)
	expect_equal(out, [1, 2, 3, 4, 5])?
	expect_equal(memcmp(bytes_ptr(data.view(2, 5)), list_ptr(out).as_const(), 0), 0)?
	expect_equal(memcmp(bytes_ptr(data.view(0, 3)), list_ptr(out).as_const(), 3), 0)?

	empty_bytes := Bytes([])
	var empty_list List[UInt8] = []
	expect_equal(memcmp(bytes_ptr(empty_bytes), list_ptr(empty_list).as_const(), 0), 0)?
}

test "offset_bytes moves a pointer by bytes and to_mut drops the read-only promise" {
	mem := calloc(3, 4)
	expect_true(mem != null)?

	if mem != null {
		mem.write(1)
		mem.offset_bytes(4).write(2)
		mem.offset_bytes(8).write(3)
		third ConstPtr[Int32] := mem.offset_bytes(8).as_const()
		expect_equal(third.read(), 3)?
		back ConstPtr[Int32] := third.offset_bytes(-8)
		expect_equal(back.read(), 1)?
		back.to_mut().write(9)
		expect_equal(mem.read(), 9)?
		free(mem)
	}
}

// expect-exit: 0
// expect-tests: passed=5 failed=0
