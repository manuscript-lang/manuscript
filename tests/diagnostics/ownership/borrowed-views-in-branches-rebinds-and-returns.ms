// conform: tags=ownership,tier-core
// conform: phase=check
// Borrowed values and views handed to a new owner through `or` RHS, `if`/`match` arms,
// rebound names, `match` on borrowing calls, `var` over `&T?` views, or owned returns
// must be cloned explicitly instead of failing later in lowering.
type Box {
	value String
}

fn maybe() String? => null

fn make_key() String => "k"

fn or_right(fallback String) Box => Box(maybe() or fallback)

fn if_branch(cond Bool, a String) Box => Box(if cond { a } else { "default" })

fn match_branch(n Int, a String) Box => Box(
	match n {
		0 => a
		_ => "default"
	}
)

fn assign_if(cond Bool, a String) String {
	var out = ""
	out = if cond { a } else { "x" }
	return out
}

fn map_get_call_arg(m Map[String, String]) Box {
	v := m.get(make_key()) or "d"
	return Box(v)
}

fn rebind_param(a String) Box {
	x := a
	return Box(x)
}

fn rebind_param_var(a String) String {
	x := a
	var y = x
	y += "!"
	return y
}

fn match_first(xs List[String]) Box {
	match xs.first() {
		s => return Box(s)
		null => return Box("none")
	}
}

fn var_first_or(xs List[String]) String {
	var x = xs.first() or "d"
	x += "!"
	return x
}

fn return_view(xs List[String]) String {
	v := xs.first() or "d"
	return v
}
// expect-error: MS3000 56:16 `first` returns a reference into `xs`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 14:52 `fallback` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `fallback.clone()` is the last resort
// expect-error: MS3000 16:56 `a` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `a.clone()` is the last resort
// expect-error: MS3000 20:14 `a` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `a.clone()` is the last resort
// expect-error: MS3000 27:21 `a` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `a.clone()` is the last resort
// expect-error: MS3000 33:16 `v` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `v.clone()` is the last resort
// expect-error: MS3000 38:16 `x` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `x.clone()` is the last resort
// expect-error: MS3000 43:13 `var y` cannot take `x`: it is borrowed, and a `var` is a value of its own; use `x` in place, or copy it with `.clone()` as a last resort
// expect-error: MS3000 50:25 `s` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `s.clone()` is the last resort
// expect-error: MS3000 63:12 `v` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `v.clone()` is the last resort
