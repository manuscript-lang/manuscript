// conform: tags=testing,tier-core
// conform: phase=check
import ConstPtr, Ptr from "@std/c.ms"

extern type CFile

export fn main() Int {
	void Ptr[CFile]()
	void ConstPtr[CFile]()
	void CFile()
	return 0
}
// expect-error: MS3000 8:10 Ptr is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?
// expect-error: MS3000 9:10 ConstPtr is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?
// expect-error: MS3000 10:10 CFile is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?
