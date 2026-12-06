// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Ptr, null_ptr from "@std/c.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
)

// A C `FILE`: only C knows its layout, so the program holds it behind a `Ptr`.
extern type CFile

extern fn tmpfile() Ptr[CFile]

extern fn fputc(value Int32, file Ptr[CFile]) Int32

extern fn fclose(file Ptr[CFile]) Int32

extern fn calloc(count, size UInt64) Ptr[Int32]

extern fn malloc(size UInt64) Ptr[Float32]

extern fn free(memory Ptr[Int32]) Void

// C's `memset` returns the memory it filled: here as the C `bool`s in it.
extern fn memset(memory Ptr[Int32], value Int32, size UInt64) Ptr[Bool]

extern fn realloc(memory Ptr[Float32], size UInt64) Ptr[Int32]

type Holder {
	file Ptr[CFile]
}

test "a C handle behind a Ptr is passed back as is and never freed" {
	file := tmpfile()
	expect_false(file.is_null())?

	copy := file
	expect_true(copy == file)?

	held := Holder(file)
	expect_equal(fputc(65, held.file), 65)?
	expect_equal(fclose(file), 0)?
	expect_true(null_ptr[CFile]().is_null())?
	expect_true(null_ptr[CFile]().to_string() == "0x0")?
}

test "a Ptr reads and writes C memory element by element" {
	numbers := calloc(4, 4)
	for index in 0..4 {
		numbers.at(index).write((index * 10 - 15).to_int32() or 0)
	}

	var sum = 0
	for index in 0..4 {
		sum += numbers.at(index).read().to_int()
	}
	expect_equal(sum, 0)?
	expect_equal(numbers.at(3).read(), 15)?
	expect_equal(numbers.at(3).at(-2).read(), -5)?
	expect_equal(numbers.at(2).address() - numbers.address(), 8)?
	free(numbers)
}

test "a C bool is false only when its byte is zero" {
	word := calloc(1, 4)
	flags := memset(word, 2, 2)
	expect_true(flags.read() == true)?
	flags.at(1).write(false)
	expect_equal(word.read(), 2)?
	expect_false(flags.at(1).read())?
	free(word)
}

test "a Ptr reads and writes Float32 values" {
	floats := malloc(8)
	floats.write(1.25)
	floats.at(1).write(-2.5)
	expect_equal(floats.read(), 1.25)?
	expect_equal(floats.at(1).read(), -2.5)?
	expect_equal(floats.at(1).at(-1).read(), 1.25)?
	free(realloc(floats, 8))
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
