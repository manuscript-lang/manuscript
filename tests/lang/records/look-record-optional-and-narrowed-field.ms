// conform: tags=records,optional,ownership
// conform: phase=test
import (
	SortedSet from "@std/collections/sorted.ms",
	expect_equal from "@std/test/test.ms",
)

type View {
	text &String
}

fn pick_view(hold s &String, present Bool) View? {
	if not present { return null }
	return View(text: s)
}

fn unwrap_view(hold s &String, present Bool) &String? {
	v := pick_view(s, present)
	if v != null { return v.text }

	return null
}

test "SortedSet[String] floor and ceiling return borrowed views cleanly" {
	var ss = SortedSet[String]()
	ss.add("alpha")
	ss.add("gamma")
	expect_equal(ss.floor("beta"), "alpha")?
	expect_equal(ss.ceiling("beta"), "gamma")?
	expect_equal(ss.floor("a"), null)?
	expect_equal(ss.ceiling("z"), null)?
}

test "narrowed optional look-record returns its borrowed field without dropping it" {
	text := "hello"
	expect_equal(unwrap_view(text, true), "hello")?
	expect_equal(unwrap_view(text, false), null)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
