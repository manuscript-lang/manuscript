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
// expect-error: MS3000 3:17 the body keeps `f`, so the signature must say so: write `move f fn(...) Type`
// expect-error: MS3000 7:13 the body keeps `f`, so the signature must say so: write `move f fn(...) Type`
// expect-error: MS3000 11:18 `&fn` does not exist, so `f` takes no `hold`; write `f fn(...) Type` (or `move` if the body keeps it)
// expect-error: MS3000 30:18 this closure outlives the statement, so it takes `s` with it, but `s` is used again at 31:11; move it at its last use, or `s.clone()` only if the original is still needed
