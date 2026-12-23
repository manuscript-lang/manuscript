// conform: tags=diagnostics
// conform: phase=check
fn crash() Int {
	return 1 / 0
}

export fn main() Int {
	values := Map[Int, Int]()
	add := values.add
	return add(value: crash(), key: 1).length()
}
// expect-error: MS3000 4:14 division by zero always faults; guard the divisor or use a nonzero constant
// expect-error: MS3000 9:19 cannot take a mutating method value of immutable `values`; declare `values` as `var` or pass `var`
// expect-error: MS2001 10:40 unknown or ambiguous member length on Void
