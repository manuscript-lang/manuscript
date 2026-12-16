// conform: tags=closures,mutation,diagnostics,tier-core
// conform: phase=check
// A closure that calls a changing closure changes what that one captured when it runs.
fn main() Void {
	var xs = ["hello"]
	grow := () => {
		xs.append("x")
	}
	again := () => {
		grow()
	}
	size := () => xs.length()
	again()
	print(f"{size()}")
}
// expect-error: MS3000 13:5 cannot invoke mutating callable while `size` still borrows the mutated value; finish using `size` first
