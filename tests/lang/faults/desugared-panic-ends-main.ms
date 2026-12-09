// conform: tags=faults
// conform: phase=run
// A panic the compiler desugars into (List.insert with an out-of-range index) ends the
// program when nothing waits on the task; the line after it never runs.
fn main() Int {
	var xs = [1, 2, 3]
	print("before")
	xs.insert(9, 0)
	print("after")
	return 0
}
