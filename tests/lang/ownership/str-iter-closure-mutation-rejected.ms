// conform: tags=ownership,strings,tier-core
// conform: phase=check
// Mutating a String via a closure inside `for part in s.split(...)` or
// `for ch in s.chars()` must be rejected even when `part`/`ch` is consumed before the
// closure call, because the loop iterator still borrows `s`.

fn split_clobber_before_use() Void {
	var s = "a".repeat(32) + "," + "b".repeat(32)
	clobber := fn() Void { s = "short" }

	for part in s.split(",") {
		clobber()
		print(part)
	}
}

fn split_clobber_after_use() Void {
	var s = "a".repeat(32) + "," + "b".repeat(32)
	clobber := fn() Void { s = "short" }

	for part in s.split(",") {
		print(part)
		clobber()
	}
}

fn chars_clobber_after_use() Void {
	var s = "a".repeat(32)
	clobber := fn() Void { s = "z" }

	for ch in s.chars() {
		print(ch)
		clobber()
	}
}
// expect-error: MS3000 12:9 cannot invoke mutating callable while a borrow of `s` is still live; finish using the borrow first
// expect-error: MS3000 23:9 cannot invoke mutating callable while a borrow of `s` is still live; finish using the borrow first
// expect-error: MS3000 33:9 cannot invoke mutating callable while a borrow of `s` is still live; finish using the borrow first
