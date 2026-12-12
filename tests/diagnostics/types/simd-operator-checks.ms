// conform: tags=testing,tier-core
// conform: phase=check
fn main() Void {
	a := Simd[Int16, 8](fill: 3)
	b := Simd[Int16, 4](fill: 4)
	x := Simd[Int, 4](fill: 3)
	if a == a {
		print(1)
	}
	print(a + b)
	print(x / x)
	print(a << 2)
}
