// conform: tags=ownership
// conform: phase=check
// A trimmed text borrows its receiver: a closure cannot answer one for `map` to store, and a
// function cannot return one of its own local, which dies at the return.
fn of_closure(lines &List[String]) List[String] {
	return lines.map(line => line.trim())
}

fn of_local(n Int) String {
	text := f"  a local text that is long enough to be heap allocated {n}  "
	return text.trim()
}

fn main() Void {
	print(of_local(1))
	print(of_closure([" a "])[0])
}
// expect-error: MS3000 6:35 cannot return a view of `line`: a returned `String` is owned and a view only borrows `line`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too
// expect-error: MS3000 11:17 cannot return a view of `text`: a returned `String` is owned and a view only borrows `text`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too
