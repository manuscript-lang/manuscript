// conform: tags=ownership,lists,optional,tier-core
// conform: phase=run
// A `null` local read in a branch (`or`) and then moved into a list holds nothing, so nothing is copied.
fn main() Void {
	x String? := null
	print(x or "absent")
	ys := [x]
	print(f"{ys}")
}
// expect-exit: 0
// expect-stdout: absent
// expect-stdout: [null]
