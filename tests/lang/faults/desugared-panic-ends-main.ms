// conform: tags=faults
// conform: phase=run
// A panic the compiler desugars into (List.truncate with a negative length) ends the
// program when nothing waits on the task; the line after it never runs.
fn main() Int {
	var xs = [1, 2, 3]
	print("before")
	xs.truncate(-1)
	print("after")
	return 0
}
