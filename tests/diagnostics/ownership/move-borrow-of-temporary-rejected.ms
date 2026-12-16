// conform: tags=ownership,tier-core
// conform: phase=check
// A `hold` borrow returned from a temporary container or self-recursive owner cannot
// move into a new owner or outlive the statement; bind the owner first or call
// `.clone()`.
type Resource {
	id Int
}

fn move Resource.close() Void! {
	print(f"close {self.id}")
	return ok()
}

type Node {
	id Int
	child Node?
}

fn move Node.close() Void! {
	print(f"close {self.id}")
	return ok()
}

fn hold Node.next() &Node {
	c := self.child
	if c != null { return c }

	return self
}

fn items() List[String] => ["a", "b"]

fn resources() List[Resource] => [Resource(1)]

fn table() Map[String, Resource] {
	return {"k": Resource(2)}
}

fn make_node() Node => Node(1, Node(2, null))

fn take_opt(x String?) Void {
	if x != null { print(x) }
}

fn peek_resource(x &Resource?) Int {
	if x != null { return x.id }
	return 0
}

fn move_string_from_temp_list() Void! {
	first := ok_or(items().first(), Error("missing"))?
	print(first)
}

fn move_resource_from_temp_list() Void! {
	r := ok_or(resources().first(), Error("missing"))?
	print(r.id)
}

fn move_resource_from_temp_map() Void! {
	r := ok_or(table().get("k"), Error("missing"))?
	print(r.id)
}

fn move_opt_from_temp_list() Void {
	take_opt(items().first())
}

fn bind_borrow_from_temp_list() Void {
	b := resources().first()
	if b != null { print(b.id) }
}

fn bind_self_recursive_temp_hold() Void {
	n := make_node().next()
	print(n.id)
}

fn valid_clone_and_in_place() Void! {
	owned := ok_or(items().first().clone(), Error("missing"))?
	print(owned)
	print(peek_resource(resources().first()))
}
// expect-error: MS3000 52:14 cannot move a borrowed value into a new owner; call `.clone()` to copy it
// expect-error: MS3000 57:10 cannot move a borrowed value into a new owner; call `.clone()` to copy it
// expect-error: MS3000 62:10 cannot move a borrowed value into a new owner; call `.clone()` to copy it
// expect-error: MS3000 67:5 cannot move a borrowed value into a new owner; call `.clone()` to copy it
// expect-error: MS3000 71:5 cannot keep a borrow of a temporary value in `b`; bind the owner to a local variable first or call `.clone()`
// expect-error: MS3000 76:5 cannot keep a borrow of a temporary value in `n`; bind the owner to a local variable first or call `.clone()`
