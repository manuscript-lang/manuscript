// conform: tags=testing,tier-core
// conform: phase=check
import Ptr from "@std/c.ms"

extern type CFile

export fn main() Int {
	void Ptr[CFile]()
	void CFile()
	return 0
}
// expect-error: MS3000 8:10 Ptr is a C pointer and has no constructor: an extern returns it, and null_ptr[T]() is the null Ptr
// expect-error: MS3000 9:10 CFile is a C pointer and has no constructor: an extern returns it, and null_ptr[T]() is the null Ptr
