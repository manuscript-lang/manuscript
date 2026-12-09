// conform: tags=diagnostics,generics,closures,try-result,tier-core
// conform: phase=check
// A bare `error(cause)` takes its success type from where it goes; with nowhere to take
// it from, the binding or the call that could not infer says so.
enum Slot[T] {
	Full(value T)
	Empty(why String)
	Unset
}

fn main() Void {
	alone := error(Error("x"))
	mapped := [1].map((v) => error(Error("n")))
	slots := [1].map((v) => Empty("n"))
	bare := Unset
	unset := [1].map((v) => Unset)
	later := () => error(Error("a"))
	print(mapped.length() + slots.length() + unset.length())
}
// expect-error: MS3080 12:14 cannot infer the success type of this result; annotate the binding, e.g. r Int! := error(cause), or pass it where a T! is expected
// expect-error: MS3080 13:30 cannot infer the success type of this result; annotate the binding, e.g. r Int! := error(cause), or pass it where a T! is expected
// expect-error: MS3080 14:29 cannot infer constructor type argument T; write the type arguments, e.g. Box[Int](...), or annotate the binding
// expect-error: MS3080 15:13 cannot infer the type of this value: Slot[T] leaves a type parameter open; annotate the binding with the full type
// expect-error: MS3080 16:18 cannot infer the type of this value: List[Slot[T]] leaves a type parameter open; annotate the binding with the full type
// expect-error: MS3080 17:20 cannot infer the success type of this result; annotate the binding, e.g. r Int! := error(cause), or pass it where a T! is expected
