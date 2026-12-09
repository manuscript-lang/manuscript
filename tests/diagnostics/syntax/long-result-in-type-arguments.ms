// conform: tags=diagnostics,generics,try-result,tier-core
// conform: phase=check
fn main() Void {
	xs := List[Result[Int, Error]]()
	print(xs.length())
}
// expect-error: MS1000 4:16-4:34 there is no Result[...] spelling; write T! instead, e.g. Int! or (fn(Int) Int)! (the failure is always Error)
// expect-fix: 4:16-4:34 "Int!"
