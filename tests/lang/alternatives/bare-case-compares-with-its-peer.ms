// conform: tags=alternatives,generics,tier-core,testing
// conform: phase=test
// A bare case of a generic enum takes its type from the other `==` operand or from the
// binding, also when that side is nullable.
import expect_equal from "@std/test/test.ms"

enum Slot[T] {
	Full(value T)
	Empty
}

test "a bare case compares with its peer" {
	s Slot[Int] := Full(1)
	o Slot[Int]? := Empty
	expect_equal(s == Empty, false)?
	expect_equal(Empty == s, false)?
	expect_equal(s == Slot.Empty, false)?
	expect_equal(Empty == Full(1), false)?
	expect_equal(s == Full(1), true)?
	expect_equal(o == Empty, true)?
	expect_equal(Empty == o, true)?
	expect_equal(o == Full(1), false)?
	expect_equal(o == null, false)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
