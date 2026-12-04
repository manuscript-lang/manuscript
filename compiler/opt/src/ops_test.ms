import (
	expect_equal from "@std/test/test.ms",

	resolve_subst from "./ops.ms",
	MIR_NONE from "@mir/mir.ms",
)

test "a substitution chain is followed to its end however long it is" {
	// Value 0 is MIR_NONE; value i is replaced by i + 1 up to the last, which stays.
	last := 500
	var subst = [MIR_NONE]
	for i in 1..last {
		subst.append((i + 1).to_uint32() or 0)
	}
	subst.append(MIR_NONE)
	expect_equal(resolve_subst(subst, 1), last.to_uint32() or 0)?
}

test "a value that replaces itself resolves to itself" {
	expect_equal(resolve_subst([MIR_NONE, 1], 1), 1)?
}
