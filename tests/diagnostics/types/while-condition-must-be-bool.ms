// conform: tags=diagnostics,tier-core
// conform: phase=check
// A while condition must be a Bool; the error names where the value was expected.
fn main() Int {
	var n = 3
	while n {
		n -= 1
	}
	return n
}
// expect-error: MS3001 6:11 expected Bool, found Int (in a while condition)
