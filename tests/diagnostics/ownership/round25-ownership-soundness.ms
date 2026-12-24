// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
import Bytes from "@std/bytes.ms"

interface Named {
	fn label() String
}

type Node {
	name String
}

fn Node.label() String => self.name.clone()

fn bad_str(hold s &String) &String => s + "!"

fn bad_bytes(hold b &Bytes) &Bytes {
	_ := b.length()
	return Bytes([1, 2])
}

fn bad_opt(hold n &Node) &Node? => Node(n.name + "!")

fn bad_res(hold n &Node) &Node! => ok(Node(n.name + "!"))

fn bad_gen[T](hold x &T, make fn() T) &T {
	_ := x
	return make()
}

fn bad_iface(hold a &Named) &Named {
	_ := a
	return Node("fresh" + "!")
}

fn ok_lit(hold s &String) &String {
	_ := s
	return "static"
}

fn ok_opt(hold n &Node, flag Bool) &Node? {
	if flag { return n }
	return null
}

fn ok_res(hold n &Node, flag Bool) &Node! {
	if flag { return ok(n) }
	return error(Error("missing"))
}

type Inner {
	name String
}

type WrapA {
	inner Inner
	items List[Int]
}

type WrapB {
	inner Inner
	items List[Int]
}

type AnyWrap = WrapA | WrapB

fn bad_typeset_mut[T AnyWrap](w &T) Void {
	w.inner.name = "x"
}

fn bad_typeset_append[T AnyWrap](w &T) Void {
	w.items.append(1)
}
// expect-error: MS3000 15:39 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 19:5 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 22:36 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 24:36 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 28:5 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 33:5 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 68:5 cannot mutate or bind `var` to immutable borrow `w`; declare `w` as `var` or pass `var`
// expect-error: MS3000 72:13 cannot mutate or bind `var` to immutable borrow `w`; declare `w` as `var` or pass `var`
