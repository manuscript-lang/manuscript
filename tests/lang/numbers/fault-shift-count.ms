// conform: tags=numbers,faults,tier-stdlib
// conform: phase=run
// conform: origin=a negative shift count faults where the shift happens
fn main() Void {
	count := -1
	print(1 << count)
}
// expect-exit: 134
// expect-stderr: shift count must not be negative, found -1
// expect-stderr:   at fault-shift-count.ms:6 in main
