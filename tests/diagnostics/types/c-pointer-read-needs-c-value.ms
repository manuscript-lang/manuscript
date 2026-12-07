// conform: tags=testing,tier-core
// conform: phase=check
import Ptr from "@std/c.ms"

extern type CFile

extern fn tmpfile() Ptr[CFile]?

fn first[T](items Ptr[T]) Ptr[T] {
	return items.at(0)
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
// expect-error: MS3000 10:18 Ptr.at needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but Ptr[T] points at T
// expect-error: MS3000 14:7 Ptr.write needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but Ptr[String] points at String
// expect-error: MS3000 20:14 Ptr.read needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but Ptr[CFile] points at CFile
