// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
fn bad_lambda_default_hold() Void {
	g := fn(hold xs &List[Int] = [0]) &List[Int] => xs
	h fn(hold &List[Int]) &List[Int] := g
	_ := h
}

fn ok_lambda_default_hold() UInt64 {
	g := fn(hold xs &List[Int] = [0]) &List[Int] => xs
	return g().length()
}
// expect-error: MS3001 5:41 expected fn(hold &List[Int]) &List[Int], found fn(hold &List[Int]) List[Int] (in the initializer of 'h')
