// conform: tags=testing,tier-core
// conform: phase=check
import Ptr, null_ptr from "@std/c.ms"

extern type CFile

extern fn tmpfile() Ptr[CFile]

fn first[T](items Ptr[T]) Ptr[T] {
	return items.at(0)
}

export fn main() Int {
	file := tmpfile()
	file.read()
	null_ptr[String]().write("text")
	return 0
}
// expect-error: MS3000 10:18 Ptr.at needs a pointer to a value C holds in memory (a sized number, Int, Float, Bool or Ptr), but Ptr[T] points at T
// expect-error: MS3000 15:10 Ptr.read needs a pointer to a value C holds in memory (a sized number, Int, Float, Bool or Ptr), but Ptr[CFile] points at CFile
// expect-error: MS3000 16:24 Ptr.write needs a pointer to a value C holds in memory (a sized number, Int, Float, Bool or Ptr), but Ptr[String] points at String
