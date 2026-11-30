// conform: tags=diagnostics,closures,tier-core
// conform: phase=check
// conform: origin=bug bash: `(x Int) => x + 1` reported "expected ')', found name 'Int'"
fn main() Void {
	double := (x Int) => x * 2
	print(f"{double(2)}")
}
// expect-error: MS1000 5:18-5:21 a closure with parameter types is written with 'fn' and its result type: fn(x Int) Int => x + 1; without 'fn', (x) => ... takes the types its context gives
