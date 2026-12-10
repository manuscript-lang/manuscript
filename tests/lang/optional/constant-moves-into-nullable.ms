// conform: tags=testing,optional,try-result,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A module constant used where a nullable is moved in (a field, an error's `kind`, a list
// item) gives the new owner its own copy; where it is only read, it is borrowed.
QUOTA := "EQUOTA-a-kind-long-enough-to-live-on-the-heap"

type Labelled {
	label String? = null
}

fn over_quota() Int! {
	return error(Error("quota exceeded", kind: QUOTA))
}

fn shown(label &String?) Bool => label != null

test "a constant moves into a nullable field, an error kind and a list" {
	held := Labelled(label: QUOTA)
	expect_equal(held.label, QUOTA)?
	expect_equal(over_quota().err().kind, QUOTA)?

	items List[String?] := [QUOTA, null]
	expect_equal(items[0], QUOTA)?
	expect_equal(shown(QUOTA), true)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
