// conform: tags=closures,strings,lists,testing,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn apply(f fn(UInt) UInt, n UInt) UInt {
	var acc UInt = 0
	for i in 0..n {
		acc += f(i)
	}
	return acc
}

fn keep(move f fn(UInt) UInt) fn(UInt) UInt {
	return f
}

test "a closure passed only to calls is released with its captures" {
	label := "a-label-longer-than-twenty-two-bytes"
	items List[UInt] := [1, 2, 3]
	var total UInt = 0
	r_end UInt := 50
	for r in 0..r_end {
		total += apply(i => label.length() + items[i % 3] + r, 4)
	}
	expect_equal(total, 12450)?
}

test "a closure that outlives the frame owns its captures" {
	label := "another-label-longer-than-twenty-two"
	kept := keep(i => label.length() + i)
	expect_equal(kept(1), 37)?
	expect_equal(apply(kept, 3), 3 * 36 + 3)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
