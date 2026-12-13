// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=foreign-syntax diagnostics
fn main() Void {
	xs Vec[Int] := []
	print(xs.length())
}
// expect-error: MS2001 5:8 unknown type Vec; run 'ms search Vec' to look up standard or project types
