// conform: tags=numbers,faults,tier-stdlib
// conform: phase=run
// conform: origin=a negative count faults for the logical right shift too
fn main() Void {
	count := -2
	print(8 >>> count)
}
// expect-exit: 134
// expect-stderr: shift count must not be negative, found -2
// expect-stderr:   at fault-shift-count-logical.ms:6 in main
