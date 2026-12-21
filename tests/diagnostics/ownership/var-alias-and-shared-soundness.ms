// conform: tags=ownership,tier-core
// conform: phase=check
// Regression tests for Copy-struct Shared.get() var aliases, var-hold forwarding of
// immutable borrows, method/index var alias exclusivity, and 0-arg var methods on Map
// entries.
import Shared, shared from "@std/shared.ms"

type Point {
	x, y Int
}

type Box {
	name String
}

fn shared_copy_var_alias() Void {
	var p = shared(Point(x: 1, y: 2))
	var r = p.get()
	r.x = 99
}

fn leak_shared_through_var_hold(var hold s &Shared[Box]) &Box {
	return s.get()
}

fn shared_clone_while_edit_live() Void {
	var s = shared(Box(name: "a"))
	var r = s.edit()
	s2 := s.clone()
	r.name = "b"
	void s2
}

fn shared_double_edit_live() Void {
	var s = shared(Box(name: "a"))
	var r = s.edit()
	void s.edit()
	r.name = "b"
}

fn list_mutate_while_var_index_live() Void {
	var xs = [Box(name: "a")]
	var r = xs[0]
	xs.append(Box(name: "b"))
	r.name = "c"
}

fn map_zero_arg_clear_while_borrowed() Void {
	var m = {"a": ["hello"]}
	s := m["a"][0]
	m["a"].clear()
	void s
}
