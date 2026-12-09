// conform: tags=records,lists,mutation,tier-io,testing
// conform: phase=test
import (
	FileHandle, OpenMode, open, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
)

// A list element passed as a `var` argument moves out of its place, changes in the
// callee and moves back, also when another `var` argument is a different local. A
// native handle has one owner, so a copy of the element faults; a large element copied
// on every call is the same mistake as a cost (a JPEG decode was quadratic in the image
// size).
type Holder {
	handles List[FileHandle] = []
	label String = ""
}

fn adopt(var holder Holder, var count Int, move handle FileHandle) Void {
	holder.handles.append(handle)
	count += 1
}

test "an element and a local are both passed as var" {
	root := expect_ok(temporary("manuscript-var-element-"))?
	path := f"{root.path()}/f"
	_written := expect_ok(write_file(path, "x").wait())?
	var holders = [Holder(), Holder()]
	var count = 0
	adopt(holders[1], count, expect_ok(open(path, OpenMode.Read))?)
	expect_equal(holders[0].handles.length(), 0)?
	expect_equal(holders[1].handles.length(), 1)?
	expect_equal(count, 1)?
}

type Plane {
	cells List[Int]
	steps Int
}

fn advance(var plane Plane, var total Int, at UInt) Void {
	plane.cells[at] += 1
	plane.steps += 1
	total += plane.cells[at]
}

test "a large element changes in place with another var argument" {
	var planes = [Plane([0].repeated(1000), 0), Plane([0].repeated(1000), 0)]
	var total = 0
	count UInt := 2000
	for i in 0..count {
		advance(planes[i % 2], total, i % 1000)
	}
	expect_equal(planes[0].steps, 1000)?
	expect_equal(planes[1].steps, 1000)?
	expect_equal(total, 3000)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
