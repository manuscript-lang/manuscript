// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// `try` of a local this function owns: the error path leaves the function, so the error moves
// into the result and the local is not dropped again (no copy, no double free).
type Door {
	name String
}

fn heap(label String, n UInt) String {
	return f"{label}-a-string-long-enough-to-live-on-the-heap-{n}-aaaaaaaaaaaaaaaaaaaaaaaaaaaa"
}

fn open(move name String, fail Bool) Door! {
	if fail { return error(Error(heap("failed", 1))) }
	return ok(Door(name))
}

fn length_of(move name String, fail Bool) UInt! {
	door := open(name, fail)
	length := (door?).name.length()
	return ok(length)
}

test "an error moves out of an owned local and an ok payload is read in place" {
	expect_equal(length_of(heap("door", 2), false).get(), heap("door", 2).length())?
	expect_equal(length_of(heap("door", 3), true).err().message, heap("failed", 1))?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
