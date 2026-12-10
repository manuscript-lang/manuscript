// conform: tags=generics,tier-core
// conform: phase=test
// A generic function takes its type argument from the type arguments of a generic
// record argument.
import expect_equal from "@std/test/test.ms"

type Box[T] {
	value T
}

fn width[T](box &Box[T]) Int => 1

test "infers the type argument of a record argument" {
	expect_equal(width(Box[String]("a")), 1)?
	expect_equal(width(Box[Bool](true)), 1)?
}
