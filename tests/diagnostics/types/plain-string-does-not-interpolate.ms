// conform: tags=diagnostics
// conform: phase=check
fn main() Void {
	total := 3
	print("total: {total}")
}
// expect-error: MS3000 4:5 local binding total is never read: the string on line 5 writes {total} as text, but only an f"..." string interpolates
