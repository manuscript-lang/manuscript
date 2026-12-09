// conform: tags=testing,tier-core
// conform: phase=check
fn main() Void {
	a := Array[Int, 3](fill: "x")
	b := Array[Int, 3](0)
	c := Array[Int, 3](value: 0)
	print(a[0] + b[0] + c[0])
}
