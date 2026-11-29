// Destructuring a borrowed view or non-move parameter yields views, and a
// last-use collection borrow (`xs.first()`) still yields a view rather than
// taking ownership of the collection.

type Pair {
	a String
	b String
}

fn take_str(move s String) Int => s.length()

fn destructure_view() Int {
	xs := [Pair("first".repeat(10), "second".repeat(10))]
	p := xs.first()
	if p != null {
		{a, b} := p
		return take_str(a) + b.length() // expect-error: `a` is a view of another value, not an owner
	}
	return 0
}

fn destructure_param(p Pair) Int {
	{a, b} := p
	return take_str(a) + b.length() // expect-error: `a` is a view of another value, not an owner
}

fn destructure_var_param(var p Pair) Int {
	{a, b} := p
	return take_str(a) + b.length() // expect-error: `a` is a view of another value, not an owner
}

fn closure_captures_local_view() fn() Int {
	xs := ["hello".repeat(10)]
	v := xs.first()
	if v != null {
		return () => v.length() // expect-error: captures `v`, which is borrowed, not owned
	}
	return () => 0
}

fn rebind_view_at_last_use() Int {
	xs := ["hello".repeat(10)]
	p := xs.first()
	if p != null {
		q := p
		return take_str(q) // expect-error: `q` is a view of another value, not an owner
	}
	return 0
}
