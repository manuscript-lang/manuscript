// conform: tags=ownership,tier-core
// conform: phase=check
// `if var v = place[key]?` borrows an entry in place, so mutating `place`
// directly or via a closure while `v` is still used must be rejected.

fn bad_map_if_var_closure() Void {
	var m = Map[String, String]()
	m.add("k", "A".repeat(120))
	cb := fn() Void {
		void m.remove("k")
	}
	if var v = m["k"]? {
		cb()
		print(v)
	}
}

fn bad_map_if_var_direct() Void {
	var m = Map[String, String]()
	m.add("k", "A".repeat(120))
	if var v = m["k"]? {
		void m.remove("k")
		print(v)
	}
}

fn bad_list_if_var_direct() Void {
	var xs = ["A".repeat(120)]
	if var v = xs[0]? {
		void xs.pop()
		print(v)
	}
}

fn bad_list_int_if_var() Void {
	var xs = [42]
	if var v = xs[0]? {
		for i in 0..200 {
			xs.append(i)
		}
		v = 999
	}
}

fn bad_map_int_if_var() Void {
	var m = {"k": 42}
	if var v = m["k"]? {
		for i in 0..200 {
			m[f"k{i}"] = i
		}
		v = 999
	}
}

fn bad_map_get_int_if_var() Void {
	var m = {"k": 42}
	if var v = m.get("k") {
		for i in 0..200 {
			m[f"k{i}"] = i
		}
		v = 999
	}
}

fn bad_writeback_after_last_use() Void {
	var xs = ["A".repeat(120)]
	if var v = xs[0]? {
		v = "B".repeat(120)
		void xs.pop()
	}
}
// expect-error: MS3000 13:9 cannot change `m` while `v` borrows it (mutable borrow, at 12:12); finish using `v` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 22:14 cannot change `m` while `v` borrows it (mutable borrow, at 21:12); finish using `v` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 30:14 cannot change `xs` while `v` borrows it (mutable borrow, at 29:12); finish using `v` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 39:13 cannot change `xs` while `v` borrows it (mutable borrow, at 37:12); finish using `v` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 49:13 cannot change `m` while `v` borrows it (mutable borrow, at 47:12); finish using `v` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 59:13 cannot change `m` while `v` borrows it (mutable borrow, at 57:12); finish using `v` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 69:14 cannot change `xs` while `v` borrows it (mutable borrow, at 67:12); finish using `v` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
