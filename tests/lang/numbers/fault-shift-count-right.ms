// conform: tags=numbers,faults,tier-stdlib
// conform: phase=run
// conform: origin=a negative count faults for the right shifts too
fn main() Void {
	count := -2
	print(8 >> count)
}
// expect-exit: 134
// expect-stderr: shift count must not be negative, found -2
// expect-stderr:   at fault-shift-count-right.ms:6 in main
