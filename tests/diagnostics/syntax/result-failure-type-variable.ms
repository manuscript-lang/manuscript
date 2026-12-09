// conform: tags=diagnostics,try-result,generics
// conform: phase=check
// A type variable cannot stand for the failure either.
fn keep[T, E](move value List[T]!E) Void {
	void value
}
// expect-error: MS1000 4:34-4:35 a result's failure is always Error; write List[T]! and return error(Error("..."))
