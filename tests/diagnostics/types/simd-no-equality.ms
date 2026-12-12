// conform: tags=testing,tier-core
// conform: phase=check
fn main() Void {
	a := Simd[Int16, 4](fill: 3)
	print(a == a)
	print(a < a)
}
