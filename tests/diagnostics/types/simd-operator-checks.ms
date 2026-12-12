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
	print(1 + a)
	print(a % a)
	print(not x)
	print(-Simd[UInt8, 4](fill: 1))
	print(Simd[Bool, 4](fill: true) + Simd[Bool, 4](fill: true))
}
