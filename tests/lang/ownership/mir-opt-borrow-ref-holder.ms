// conform: tags=ownership,tier-core
// conform: phase=test
// Regression test for opt_inst_borrows_inputs missing mir_ty_holds_borrow_or_ref:
// both cpe_move_across (clone+drop elimination) and opt_strfuse (in-place concat)
// must treat values holding &T or nested borrowed fields as keeping the owner borrowed.

import expect_equal from "@std/test/test.ms"

type StrRef {
	s &String
}

type OuterRef {
	r StrRef
}

fn make_ref(hold s &String) StrRef {
	return StrRef(s: s)
}

fn consume(s String) UInt {
	return s.length()
}

test "cpe_move_across preserves owner while call-returned ref holder is live" {
	owner := "abcdefghijklmnopqrstuvwxyz-1234567890" + "!"
	r := make_ref(owner)
	n := consume(owner.clone())
	clobber := "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX" + "?"
	expect_equal(r.s.clone(), "abcdefghijklmnopqrstuvwxyz-1234567890!")?
	expect_equal(n, 38)?
	expect_equal(clobber.length(), 39)?
}

test "cpe_move_across preserves owner while nested TypeNew ref holder is live" {
	owner := "0123456789-abcdefghijklmnopqrstuvwxyz" + "!"
	o := OuterRef(r: StrRef(s: owner))
	n := consume(owner.clone())
	clobber := "YYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYYY" + "?"
	expect_equal(o.r.s.clone(), "0123456789-abcdefghijklmnopqrstuvwxyz!")?
	expect_equal(n, 38)?
	expect_equal(clobber.length(), 39)?
}

test "opt_strfuse preserves owner while ref holder is live across concat" {
	owner := "abcdefghijklmnopqrstuvwxyz-1234567890" + "!"
	r := make_ref(owner)
	grown := owner + "-extra-bytes-to-force-realloc-0123456789"
	before := r.s.clone()
	expect_equal(before, "abcdefghijklmnopqrstuvwxyz-1234567890!")?
	expect_equal(grown.length(), 78)?
}
