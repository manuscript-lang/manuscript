// conform: tags=ownership,tier-core
// conform: phase=check
type Box {
	name String
	items List[Int]
}

fn Box.bad_imm_self() Void {
	self.name = "mutated"
	self.items.append(1)
}

fn alias_two(var a &Box, var b &Box) Void {
	a.items.append(1)
	b.items.append(2)
}

fn mut_and_read_box(var a &Box, b &Box) UInt {
	a.items.clear()
	return b.items.length()
}

fn var Box.bad_self_alias() Void {
	alias_two(self, self)
	_ := mut_and_read_box(self, self)
}

fn uaf_list_scope() String {
	var out List[&Box] = []
	if true {
		b := Box("local", [1])
		out = [b]
	}
	return out[0].name.clone()
}

fn uaf_list_return(hold other &Box) List[&Box] {
	b := Box("local", [1])
	return [other, b]
}

fn mut_while_borrowed_list() Void {
	var b = Box("a", [1])
	refs List[&Box] := [b]
	b = Box("b", [2])
	print(refs[0].name)
}

fn mut_and_read_list(var a &List[Int], b &List[Int]) UInt {
	a.clear()
	return b.length()
}

fn bad_1d_alias() UInt {
	var xs = [[1, 2]]
	return mut_and_read_list(xs[0], xs[0])
}

fn bad_2d_freeze() Int {
	var cube = [[[1, 2]]]
	r := cube[0][0]
	cube[0][0].append(3)
	return r[0]
}
// expect-error: MS3000 9:5 cannot mutate immutable `self`; write `fn var` in the method declaration
// expect-error: MS3000 10:16 cannot mutate immutable `self`; write `fn var` in the method declaration
// expect-error: MS3000 24:5 argument overlaps with mutated `self` in the same call; avoid borrowing and mutating `self` together
// expect-error: MS3000 32:9 borrowed value cannot be stored in `out` because `b` lives in a shorter scope; clone it or move `b` to an outer scope
// expect-error: MS3000 30:5 borrow `out` outlives its owner `b`; declare `b` in an outer scope or clone before storing
// expect-error: MS3000 39:5 returned borrow outlives its owner; return an owned value or borrow from a `hold` parameter
// expect-error: MS3000 45:5 cannot mutate `b` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 56:12 argument overlaps with mutated `xs` in the same call; avoid borrowing and mutating `xs` together
// expect-error: MS3000 62:16 cannot mutate `cube` while a borrow of it is still live; finish using the borrow first, or clone before mutating
