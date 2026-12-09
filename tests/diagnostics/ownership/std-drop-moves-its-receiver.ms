// conform: tags=diagnostics,ownership
// conform: phase=check
// A standard type's `drop` takes its receiver, so the value cannot be used after it.
import StdList from "@std/internal/list.ms"

fn main() Void {
	var xs = StdList[Int]()
	xs.append(3)
	xs.drop()
	print(xs.length())
}
// expect-error: MS3000 9:5 `xs` is moved here but used again at 10:11; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `xs.clone()` only if a second owner is truly needed
