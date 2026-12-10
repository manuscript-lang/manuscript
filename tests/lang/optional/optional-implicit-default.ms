// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_false from "@std/test/test.ms"

type Config {
	name String
	limit UInt?
}

fn find(name &String, limit UInt?, tag &String?) UInt {
	l := limit
	if l != null { return l }

	return name.length()
}

test "defaults" {
	c := Config(name: "a")
	expect_false(c.limit != null)?
	expect_equal(find("abc"), 3)?
	expect_equal(find("abc", 7), 7)?
	expect_equal(find("abc", tag: "x"), 3)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
