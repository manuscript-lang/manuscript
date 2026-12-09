// conform: tags=ownership,tier-core
// conform: phase=check
// Moving a field out of a narrowed optional consumes the optional's payload whole, so
// taking a field into a `var` or assignment before the narrowed local's last use must
// be rejected instead of silently clearing the remaining fields.
type Pair {
	head String
	tail Int
}

fn make_pair() Pair? => Pair(head: "ok", tail: 42)

fn var_before_last() Int {
	x := make_pair()

	if x != null {
		var saved String? = x.head
		if saved != null { return x.tail }
	}

	return 0
}

fn assign_before_last() Int {
	x := make_pair()
	var saved = ""

	if x != null {
		saved = x.head
		if saved.length() > 0 { return x.tail }
	}

	return 0
}

fn move_at_last() Int {
	x := make_pair()
	var saved = ""

	if x != null {
		n := x.tail
		saved = x.head
		return n + (saved.length().to_int() or 0)
	}

	return 0
}
// expect-error: MS3000 17:31 `x.head` belongs to `x`, so a new owner would get a hidden copy; use it in place, or write `x.head.clone()` only if a second owner is truly needed, or move it by using the field at the last use of the record
// expect-error: MS3000 29:19 `x.head` belongs to `x`, so a new owner would get a hidden copy; use it in place, or write `x.head.clone()` only if a second owner is truly needed, or move it by using the field at the last use of the record
