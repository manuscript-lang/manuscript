// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

interface Sink[T] {
	fn put(value &T) String
}

// The fields do not mention `T`, so `Port[Int]` and `Port[String]` have one layout.
type Port[T] {
	id Int
}

fn Port[T].put(value &T) String => f"{self.id}:{value}"

test "two instances with equal fields box with their own vtables" {
	a := Port[Int](1)
	b := Port[String](2)
	var ints List[Sink[Int]] = [a]
	var texts List[Sink[String]] = [b]
	expect_equal(ints[0].put(7), "1:7")?
	expect_equal(texts[0].put("hi"), "2:hi")?
}
