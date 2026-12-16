// conform: tags=testing,tier-core
// conform: phase=check
fn main() Void {
	xs := [1, 2]
	xs.for_each((var n) => n += 1)
}
// expect-error: MS3000 5:8 cannot mutate immutable `xs` via a `var` parameter; declare `xs` as `var`
