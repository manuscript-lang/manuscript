// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check

type Box {
	val Int
}

CONST_LIST := [1, 2, 3]

CONST_OPT List[Int]? := [9]

// --- C1a: Copy &Int? place return must enforce borrow-freeze on source ---
fn first_opt(var hold xs &List[Int]) &Int? {
	if xs.length() == 0 { return null }
	return xs[0]
}

fn bad_copy_opt_freeze() Void {
	var xs = [1, 2, 3]
	if var p = first_opt(xs) {
		xs.clear()
		p = 99
		_ := p
	}
}

// --- C1b: var hold function returning &Box? must reject immutable hold param ---
fn bad_var_hold_opt(var hold a &Box, hold b &Box) &Box? {
	_ := a
	return b
}

// --- C2: Place-returning &T functions must reject local const aliases & var hold consts ---
fn bad_local_int(hold a &Box) &Int {
	_ := a
	c := 42
	return c
}

fn bad_local_const(hold a &List[Int]) &List[Int] {
	_ := a
	c := CONST_LIST
	return c
}

fn bad_var_const(var hold a &Box, flag Bool) &Int {
	if flag { return 42 }
	return a.val
}

// Valid cases (must produce no diagnostics):
fn ok_const_opt(hold a &List[Int], flag Bool) &List[Int]? {
	if flag { return CONST_OPT }
	return a
}

fn ok_null_var(var hold a &Box, flag Bool) &Box? {
	if flag { return a }
	return null
}

// --- C6: Non-generic resource-owning closure immutable alias duplication ---
type Res {
	id Int
}

fn move Res.close() Void! => ok()

type FnBox {
	cb fn() Int
}

fn bad_closure_alias_dup() Int {
	r := Res(id: 1)
	f := fn() Int => r.id
	g := f
	b1 := FnBox(cb: f)
	b2 := FnBox(cb: g)
	return b1.cb() + b2.cb()
}
