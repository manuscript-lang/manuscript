// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, fail from "@std/test/test.ms"

test "maps and sets keep distinct keys after removal to empty" {
	var m = Map[String, Int]()
	m.add(key: "cap", value: 1)
	m.remove("cap")
	m.add(key: "pen", value: 2)
	m.add(key: "cap", value: 3)
	if m.length() != 2 { return fail(f"without: length {m.length()}") }

	expect_equal(m["pen"], 2)?
	expect_equal(m["cap"], 3)?

	var n = Map[Int, Int]()
	n.add(key: 1, value: 10)
	n.remove(key: 1)
	n.add(key: 2, value: 20)
	n.add(key: 1, value: 30)
	if n.length() != 2 { return fail(f"remove: length {n.length()}") }

	expect_equal(n[2], 20)?
	expect_equal(n[1], 30)?

	var s = Set[String]()
	s.add("cap")
	s.remove("cap")
	s.add("pen")
	s.add("cap")
	if s.length() != 2 { return fail(f"set: length {s.length()}") }
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
