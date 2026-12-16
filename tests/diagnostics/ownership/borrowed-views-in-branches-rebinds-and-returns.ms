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

fn or_right(fallback &String) Box => Box(maybe() or fallback)

fn if_branch(cond Bool, a &String) Box => Box(if cond { a } else { "default" })

fn match_branch(n Int, a &String) Box => Box(
	match n {
		0 => a
		_ => "default"
	}
)

fn assign_if(cond Bool, a &String) String {
	var out = ""
	out = if cond { a } else { "x" }
	return out
}

fn map_get_call_arg(m &Map[String, String]) Box {
	v := m.get(make_key()) or "d"
	return Box(v)
}

fn rebind_param(a &String) Box {
	x := a
	return Box(x)
}

fn rebind_param_var(a &String) String {
	x := a
	var y = x
	y += "!"
	return y
}

fn match_first(xs &List[String]) Box {
	match xs.first() {
		s => return Box(s)
		null => return Box("none")
	}
}

fn var_first_or(xs &List[String]) String {
	var x = xs.first() or "d"
	x += "!"
	return x
}

fn return_view(xs &List[String]) String {
	v := xs.first() or "d"
	return v
}
// expect-error: MS3000 14:38 cannot move value borrowed from `fallback` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 16:43 cannot move value borrowed from `a` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 18:42 cannot move value borrowed from `a` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 27:5 cannot move value borrowed from `a` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 28:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 33:12 cannot move borrowed value `v` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 38:12 cannot move borrowed value `x` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 43:9 cannot move borrowed value `x` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 45:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 50:21 cannot move borrowed value `s` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 56:9 cannot move value borrowed from `xs` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 58:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 63:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
