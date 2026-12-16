// conform: tags=ownership,closures
// conform: phase=check
fn bad_identity(f fn() Int) fn() Int {
	return f
}

fn bad_wrap(f fn() Int) fn() Int {
	return () => f()
}

fn bad_hold(hold f fn() Int) Int {
	return f()
}

fn good_identity(move f fn() Int) fn() Int {
	return f
}

fn good_sync(f fn() Int) Int {
	g := f
	return g()
}

fn global_fn() Int {
	return 42
}

fn indirect_escape(apply fn(move fn() Int) fn() Int) fn() Int {
	s := "hello".clone()
	out := apply(() => (s.length().to_int() or 0))
	print(s)
	return out
}

fn main() Void {
	s := "ok".clone()
	print(good_sync(() => (s.length().to_int() or 0)))
	print(s)

	kept := good_identity(global_fn)
	print(kept())
	void bad_identity(global_fn)
	void bad_wrap(global_fn)
	void bad_hold(global_fn)
	void indirect_escape(good_identity)
}
// expect-error: MS3000 4:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 8:5 function parameter `f` is captured by an escaping closure; mark it `move f`
// expect-error: MS3000 32:5 returned borrow outlives local `s`; return an owned `.clone()` instead
// expect-error: MS3000 30:5 escaping closure cannot borrow `s`; clone `s` first or move it at its last use
