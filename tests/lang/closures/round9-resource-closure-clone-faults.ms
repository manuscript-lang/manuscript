// conform: tags=closures,resources,faults,tier-core
// conform: phase=run
// Cloning a type-erased escaping closure that owns a Closeable resource faults
// via MG_BLOCK_CLONE_DENY instead of shallow-copying the resource and double-closing.
type Handle {
	id Int
}

fn move Handle.close() Void! {
	print(f"close {self.id}")
	return ok()
}

fn Handle.id_val() Int {
	return self.id
}

fn make_resource_closure() fn() Int {
	h := Handle(id: 7)
	return () => h.id_val()
}

fn dup_fn(move f fn() Int) fn() Int {
	return f.clone()
}

fn main() Void {
	rfn := make_resource_closure()
	g := dup_fn(rfn)
	print(f"{g()}")
}
// expect-exit: 134
// expect-stdout: close 7
// expect-stderr: copy of a value that has one owner
// expect-stderr:   at round9-resource-closure-clone-faults.ms:24 in dup_fn
// expect-stderr:   at round9-resource-closure-clone-faults.ms:29 in main
