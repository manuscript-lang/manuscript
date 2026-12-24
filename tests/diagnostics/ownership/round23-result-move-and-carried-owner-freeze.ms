// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
type MixedBox {
	view &String
	owned String
}

fn ok_text() String! => ok("hello" + " world")

fn err_text() String! => error(Error("boom" + "!"))

fn consume_box(b MixedBox) UInt => b.owned.length()

fn c5_result_get_move_while_borrowed() Void {
	r := ok_text()
	v := r.get().view(0, 3)
	x := r.get()
	print(v)
	print(x)
}

fn c5_result_err_move_while_borrowed() Void {
	r := err_text()
	e := r.err().message.view(0, 3)
	x := r.err()
	print(e)
	print(x)
}

fn c6_mutate_carried_owner_while_borrowed() Void {
	s := "hello" + " world"
	var b = MixedBox(s, "owned" + " value")
	p := b.owned.view(0, 5)
	b.owned = "replaced"
	print(p)
}

fn c6_move_carried_owner_while_borrowed() Void {
	s := "hello" + " world"
	b := MixedBox(s, "owned" + " value")
	p := b.owned.view(0, 5)
	_ := consume_box(b)
	print(p)
}

fn c6_carried_owner_scope_escape() Void {
	s := "hello" + " world"
	var p = ""

	if true {
		b := MixedBox(s, "owned" + " value")
		p = b.owned.view(0, 5)
	}

	print(p)
}

fn c6_list_of_carried_owner_mutated_while_borrowed() Void {
	s := "hello" + " world"
	var xs = [MixedBox(s, "owned" + " value")]
	p := xs[0].owned.view(0, 5)
	xs.clear()
	print(p)
}
// expect-error: MS3000 17:12 cannot move `r` while a borrow of it is still live; finish using the borrow first, or clone before moving
// expect-error: MS3000 25:12 cannot move `r` while a borrow of it is still live; finish using the borrow first, or clone before moving
// expect-error: MS3000 34:5 cannot mutate `b` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 42:10 cannot move `b` while a borrow of it is still live; finish using the borrow first, or clone before moving
// expect-error: MS3000 52:9 cannot move a borrowed value into a new owner; call `.clone()` to copy it
// expect-error: MS3000 52:9 borrowed value cannot be stored in `p` because `b` lives in a shorter scope; clone it or move `b` to an outer scope
// expect-error: MS3000 50:5 borrow `p` outlives its owner `b`; declare `b` in an outer scope or clone before storing
// expect-error: MS3000 62:8 cannot mutate `xs` while a borrow of it is still live; finish using the borrow first, or clone before mutating
