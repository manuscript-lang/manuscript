// conform: tags=generics,interpolation,maps,parser,tier-core
// conform: phase=run
fn main() Void {
	xs := List[Simd[Int, 4]]()
	m := Map[String, Simd[Float32, 4]]()
	arrs := List[Array[Int, 2]]()
	s := f"{{"a": 1}.length()}"
	print(f"{xs.length()} {m.length()} {arrs.length()} {s}")
}
// expect-exit: 0
// expect-stdout: 0 0 0 1
