// conform: tags=try-result,generics,lists,tier-core
// conform: phase=check
// Each place that gives a bare `error(cause)` or `ok(value)` its type: a return, a typed
// argument, an annotated binding, a list element, a generic result, and the other side
// of `==` or `!=`.
fn fail() Int! => error(Error("no"))

fn generic[T](move cause Error) T! => error(cause)

fn take(r Int!) Bool => r.is_ok()

fn main() Void {
	r Int! := error(Error("x"))
	items List[Int!] := [ok(1), error(Error("two"))]
	g String! := generic(Error("g"))
	print(take(error(Error("y"))))
	print(fail() == error(Error("no")))
	print(error(Error("no")) != fail())
	print(fail() != ok(1))
	print(r.is_ok() or g.is_ok() or items.length() == 0)
}
// expect-exit: 0
