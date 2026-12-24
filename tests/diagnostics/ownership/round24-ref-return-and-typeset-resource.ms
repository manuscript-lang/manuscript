// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
type Node {
	name String
}

fn hold Node.pick(tag String) &Node => Node(self.name + ":" + tag)

fn make_node(hold s &String) &Node {
	return Node(s.clone())
}

type Inner {
	id Int
}

fn move Inner.close() Void! => ok()

type BoxA {
	inner Inner
}

type BoxB {
	inner Inner
}

type AnyBox = BoxA | BoxB

fn bad_borrow[T AnyBox](b &T) Inner => b.inner

fn bad_temp[T AnyBox](make fn() T) Inner => make().inner
// expect-error: MS3000 7:40 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 10:5 a `&` result must borrow from a `hold` parameter; remove `&` or return a part of a `hold` argument
// expect-error: MS3000 29:40 cannot return a borrowed value; return `.clone()`, or mark the source parameter `hold` and return `&`
// expect-error: MS3000 31:45 returned borrow outlives its owner; return an owned `.clone()` instead
