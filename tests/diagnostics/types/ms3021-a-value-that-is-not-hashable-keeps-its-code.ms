// conform: tags=diagnostics,tier-core
// conform: phase=check
// A value that does not fit a Hashable position reports the Hashable code, not the
// general mismatch code.
fn takes(x &Hashable) Void {
	...
}

fn main() Void {
	takes([1.5])
}
// expect-error: MS3021 10:11 expected Hashable, found List[Float] (in argument 'x' of takes); List[Float] does not satisfy Hashable by its own methods (hash is missing); declare each operation as a method of List[Float] with the interface's exact signature
