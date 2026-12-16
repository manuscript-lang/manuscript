// conform: tags=diagnostics
// conform: phase=check
export fn main() UInt {
	values := [1, 2]
	values.insert(3, 9)
	return values.length()
}
// expect-error: MS3000 5:12 cannot mutate immutable `values` via a `var` parameter; declare `values` as `var`
