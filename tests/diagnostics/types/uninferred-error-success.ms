// conform: tags=testing,tier-core
// conform: phase=check
fn missing_context() Void {
	_outcome := error(Error("missing"))
}
// expect-error: MS3080 4:17 cannot infer the success type of this result; annotate the binding, e.g. r Int! := error(cause), or pass it where a T! is expected
