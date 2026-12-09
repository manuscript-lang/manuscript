// conform: tags=generics
// conform: phase=test

import expect_equal from "@std/test/test.ms"

fn size_name[T](move value T) String {
	return f"{value}"
}

fn wrap(n Int) String? {
	return size_name[Int](n)
}

fn same[T](move value T) T {
	return value
}

fn lifted(n Int) Int? {
	return same[Int](n)
}

test "a written type argument is the instance even where a nullable is expected" {
	expect_equal(wrap(4) or "", "4")?
	expect_equal(lifted(4) or 0, 4)?
}
