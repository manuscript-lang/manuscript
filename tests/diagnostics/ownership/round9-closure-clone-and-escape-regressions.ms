// conform: tags=ownership,closures,diagnostics,tier-core
// conform: phase=check
// Regression tests for Round 9 HIR closure clone and escape soundness:
// 1. Escaping a closure via `.clone()` must mark the source closure escaping.
// 2. Escaping a mutating bound method (directly or via `.clone()`, concrete or interface) is rejected.
// 3. Nested escaping closure capturing a borrowing closure must reject the borrow.
// 4. Cloning or duplicating a closure that owns a Closeable resource is rejected.
// 5. Cloning a local borrowing closure preserves its borrow freeze on the captured owner.
type Handle {
	id Int
}

fn move Handle.close() Void! {
	return ok()
}

fn use_handle(h &Handle) Int {
	return h.id
}

type SmallCounter {
	n Int
}

fn var SmallCounter.inc() Void {
	self.n += 1
}

interface Counter {
	var fn bump() Void
}

type BoxCounter {
	n Int
}

fn var BoxCounter.bump() Void {
	self.n += 1
}

fn make_counter() Counter {
	return BoxCounter(n: 0)
}

fn bad_iface_var_temp() Void {
	f := make_counter().bump
	void f
}

fn bad_return_cloned_closure() fn() UInt {
	s := "hello".repeat(4)
	f := () => s.length()
	g := f.clone()
	void s.length()
	return g
}

fn bad_return_cloned_mut_method() fn(Int) Void {
	var xs = [1, 2]
	f := xs.append
	return f.clone()
}

fn bad_return_copy_mut_method() fn() Void {
	var c = SmallCounter(n: 0)
	return c.inc
}

fn bad_return_iface_mut_method() fn() Void {
	var c Counter = BoxCounter(n: 0)
	return c.bump
}

fn bad_nested_escape(h &Handle) fn() Int {
	f := () => use_handle(h)
	g := () => f()
	return g
}

fn bad_return_borrowed_fn_clone(f fn() Int) fn() Int {
	return f.clone()
}

fn bad_clone_resource_closure() List[fn() Int] {
	h := Handle(id: 1)
	f := () => use_handle(h)
	g := f.clone()
	return [f, g]
}

fn bad_dup_resource_closure() List[fn() Int] {
	h := Handle(id: 2)
	f := () => use_handle(h)
	return [f, f]
}

fn bad_mutate_through_cloned_borrow() UInt {
	var xs = [1, 2]
	f := () => xs.length()
	g := f.clone()
	xs.append(3)
	return g()
}
