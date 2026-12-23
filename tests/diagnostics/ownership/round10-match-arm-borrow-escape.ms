// conform: tags=diagnostics
// conform: phase=check
// Regression test for Round 10 HIR ownership soundness fix:
// Scoped closures and borrowed look-records cannot escape a match expression arm
// after their arm-local owner goes out of scope.
type Look {
	s &String
}

fn bad_match_closure_escape() String {
	f := match 1 {
		1 => {
			s := "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" + "_bbbbbbbb"
			fn() String => s.clone()
		}
		_ => fn() String => ""
	}

	return f()
}

fn bad_match_look_escape() UInt {
	v := match 1 {
		1 => {
			s := "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" + "_bbbbbbbb"
			Look(s: s)
		}
		_ => Look(s: "ok")
	}

	return v.s.length()
}

fn bad_match_bool_look_escape(flag Bool) UInt {
	v := match flag {
		true => {
			s := "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" + "_bbbbbbbb"
			Look(s: s)
		}
		false => Look(s: "ok")
	}

	return v.s.length()
}
// expect-error: MS3000 12:9 borrow outlives its owner `s`; declare `s` in an outer scope or clone before storing
// expect-error: MS3000 24:9 borrow outlives its owner `s`; declare `s` in an outer scope or clone before storing
// expect-error: MS3000 36:9 borrow outlives its owner `s`; declare `s` in an outer scope or clone before storing
