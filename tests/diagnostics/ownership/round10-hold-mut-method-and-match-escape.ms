// conform: tags=diagnostics
// conform: phase=check
// Regression tests for Round 10 checker soundness fixes:
// 1. fn hold implementation cannot satisfy a non-hold interface operation
// 2. Mutating bound method values on immutable locals (both ref/for-loop and value locals) are rejected
type Box {
	s String
}

interface Picker {
	fn pick(hold fallback &String) &String
}

fn hold Box.pick(hold fallback &String) &String {
	return self.s
}

fn bad_iface_hold(hold fallback &String) &String {
	p Picker := Box(s: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" + "_bbbbbbbb")
	return p.pick(fallback)
}

type Counter {
	n Int
}

fn var Counter.inc() Int {
	self.n += 1
	return self.n
}

fn bad_imm_ref_bound_method() Int {
	xs := [Counter(n: 1)]
	var total = 0

	for c in xs {
		f := c.inc
		total += f()
	}

	return total
}

fn bad_imm_val_bound_method() UInt {
	xs := [1, 2]
	f := xs.append
	f(3)
	return xs.length()
}
// expect-error: MS3001 19:17 expected Picker, found Box (in the initializer of 'p'); Box does not satisfy Picker (pick must not be `fn hold`)
// expect-error: MS3000 37:16 cannot take a mutating method value of immutable `c`; declare `c` as `var` or pass `var`
// expect-error: MS3000 46:13 cannot take a mutating method value of immutable `xs`; declare `xs` as `var` or pass `var`
