// conform: tags=testing,tier-core
// conform: phase=check
import ConstPtr, Ptr from "@std/c.ms"

extern type CFile

extern fn tmpfile() Ptr[CFile]?

fn first[T](items ConstPtr[T]) List[T] {
	return items.copy(1)
}

fn bad_copy(s ConstPtr[String]) List[String] {
	return s.copy(1)
}

fn bad_write(s Ptr[String]) Void {
	s.write("text")
}

export fn main() Int {
	file := tmpfile()
	if file != null {
		file.read()
	}
	return 0
}
// expect-error: MS3000 10:18 ConstPtr.copy needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but ConstPtr[T] points at T
// expect-error: MS3000 14:14 ConstPtr.copy needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but ConstPtr[String] points at String
// expect-error: MS3000 18:7 Ptr.write is not available here: copy C memory out with `p.copy(count)`, keep memory you write in a `CMemory`, or let a C function do the write; to start a buffer at an offset, pass `bytes_ptr(data.view(start, end))`
// expect-error: MS3000 24:14 Ptr.read needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but Ptr[CFile] points at CFile
