// conform: tags=testing,tier-core
// conform: phase=check
fn main() Void {
	a Simd[Int16, 3] := Simd[Int16, 3](fill: 1)
	print(a.lane(0))
}
