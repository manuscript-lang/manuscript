// conform: tags=ownership,tier-core
// conform: phase=run
// `v := xs.first() or d` views the element or a default its scope keeps: nothing is copied.
fn show(xs &List[String]) UInt {
	v := xs.first() or "default-long-string-value"
	print(v)

	w := xs.last() or f"made-{xs.length()}"
	print(w)
	return v.length() + w.length()
}

fn main() Void {
	print(show([]))
	print(show(["a", "b"]))
	for i in 0..3 {
		print(show([f"x{i}"]))
	}
}
// expect-exit: 0
// expect-stdout: default-long-string-value
// expect-stdout: made-0
// expect-stdout: 31
// expect-stdout: a
// expect-stdout: b
// expect-stdout: 2
// expect-stdout: x0
// expect-stdout: x0
// expect-stdout: 4
// expect-stdout: x1
// expect-stdout: x1
// expect-stdout: 4
// expect-stdout: x2
// expect-stdout: x2
// expect-stdout: 4
