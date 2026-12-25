// conform: tags=ownership,tier-core
// conform: phase=run
fn write_outer(var x &Int) Void {
	f := () => { x = 99 }
	f()
}

fn write_outer_with_param(var x &Int) Int {
	f := fn(a Int) Int {
		x = 77
		return a
	}
	return f(12)
}

type TryBox {
	res Int!
	buf String
}

fn make_box() TryBox {
	return TryBox(error(Error("fail")), "heap-allocated-string-value".clone())
}

fn try_field_err() Int! {
	v := make_box().res?
	return ok(v)
}

fn main() Void {
	var a = 1
	write_outer(a)
	print(a)
	var b = 2
	r := write_outer_with_param(b)
	print(b)
	print(r)
	print(try_field_err().is_error())
}
// expect-exit: 0
// expect-stdout: 99
// expect-stdout: 77
// expect-stdout: 12
// expect-stdout: true
