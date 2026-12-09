// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import (ConstPtr, Ptr from "@std/c.ms")

extern type Node {
	v Int64
	next Ptr[Node]?
}

extern fn free(p Ptr[Void]) Void

fn freed_too_early(p Ptr[Node]) Ptr[Node]? {
	n := p.read()
	free(p)
	return n.next
}

fn replaced_while_changing(p Ptr[Node]) Void {
	var n = p.read()
	p.write(Node(v: 1))
	n.v = 2
}

fn freed_after_last_use(p Ptr[Node]) Ptr[Node]? {
	n := p.read()
	next := n.next
	free(p)
	return next
}

fn many_readers(p Ptr[Node], c ConstPtr[Node]) Int64 {
	a := p.read()
	b := p.read()
	x := c.read()
	return a.v + b.v + x.v
}
// expect-error: MS3000 15:10 cannot change `p` while `n` borrows it (binding of a part of it, at 14:5); finish using `n` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 21:5 cannot change `p` while `n` borrows it (mutable borrow, at 20:9); finish using `n` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
