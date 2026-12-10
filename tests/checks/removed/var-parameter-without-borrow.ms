// removed: `var` before a parameter type without `&`, such as `fn f(var xs List[Int])`
// use: `var` borrows the argument to change it, so write `var x &T`
// fix: none: write `&` before the type
fn grow(var xs List[Int]) Void {
	xs.append(1)
}

fn main() Void {
	var xs List[Int] = []
	grow(xs)
	print(f"{xs.length()}")
}
