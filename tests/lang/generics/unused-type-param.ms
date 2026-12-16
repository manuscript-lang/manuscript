// conform: tags=generics,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Box {
	value Int
}

fn Box.tag[T]() Int => return self.value + 10

fn size_of[T]() Int => return 8

fn reversed[A, B](b B, a A) Int => return 42

test "generic functions and methods with unused or reordered type parameters" {
	b := Box(value: 5)
	s := "hi"
	expect_equal(size_of[Int](), 8)?
	expect_equal(b.tag[String](), 15)?
	expect_equal(reversed[String, Int](1, s), 42)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
