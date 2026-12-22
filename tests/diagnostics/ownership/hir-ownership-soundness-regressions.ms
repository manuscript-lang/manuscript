// conform: tags=ownership,diagnostics
// conform: phase=check
type View {
	text &String
}

fn take_list(xs List[Int]) Void {
	void xs
}

fn take_str(s String) Void {
	void s
}

fn take_fn(move f fn() UInt) Void {
	void f
}

fn store_view(hold s &String, var out &List[View]) Void {
	out.append(View(text: s))
}

fn apply_view(f fn() Void, v View) Void {
	f()
	print(v.text)
}

fn apply_list(f fn() Void, xs &List[Int]) Void {
	f()
	print(f"{xs[0]}")
}

fn cond_move_borrow(flag Bool) Void {
	xs := [1, 2, 3]
	if flag { take_list(xs) }
	print(f"{xs.length()}")
}

fn move_while_borrowed() Void {
	s := "hello".clone()
	v := View(text: s)
	take_str(s)
	print(v.text)
}

fn move_while_closure_borrows() Void {
	s := "hello".clone()
	f := fn() UInt {
		return s.length()
	}
	take_str(s)
	print(f"{f()}")
}

fn var_arg1_escape(flag Bool) Void {
	var views List[View] = []

	if flag {
		inner := "ephemeral".clone()
		store_view(inner, views)
	}
	print(views[0].text)
}

fn closure_sibling_borrow() Void {
	var s = "hello".clone()
	v := View(text: s)
	f := fn() Void {
		s = "world".clone()
	}
	apply_view(f, v)
}

fn closure_var_alias_mut() Void {
	var xs = [1, 2, 3]
	f := fn() Void {
		var r = xs
		r.clear()
	}
	apply_list(f, xs)
}

fn call_moved_closure() Void {
	x := "hi".clone()
	f := fn() UInt {
		return x.length()
	}
	take_fn(f)
	print(f"{f()}")
}

fn capture_moved_local() Void {
	s := "hello".clone()
	take_str(s)
	f := fn() UInt {
		return s.length()
	}
	print(f"{f()}")
}
