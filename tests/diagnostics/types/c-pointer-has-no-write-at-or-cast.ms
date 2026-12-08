// conform: tags=testing,tier-core
// conform: phase=check
import CMemory, ConstPtr, Ptr, list_ptr from "@std/c.ms"

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], size UInt64) Ptr[Void]?

fn step(p Ptr[Int32]) Int32 {
	return p.at(1).read()
}

fn store(p Ptr[Int32]) Void {
	p.write(1)
}

fn forge() CMemory[Int32] {
	return CMemory[Int32](1000, null)
}

fn recast(p Ptr[Int32]) Ptr[Int64] {
	return p.cast[Int64]()
}

fn offset_for_c(dst, src Ptr[Int32]) Void {
	void memcpy(dst.at(1), src.at(2), 4)
}
// expect-error: MS2001 8:14 unknown or ambiguous member at on Ptr[Int32]; available: address, as_const, equals, read, to_fn, to_string
// expect-error: MS2001 12:7 unknown or ambiguous member write on Ptr[Int32]; available: address, as_const, equals, read, to_fn, to_string
// expect-error: MS3000 16:12 CMemory[T] is opaque outside @std/c.ms: it cannot be constructed here; use the functions @std/c.ms exports
// expect-error: MS2001 20:14 unknown or ambiguous member cast on Ptr[Int32]; available: address, as_const, equals, read, to_fn, to_string
// expect-error: MS2001 24:21 unknown or ambiguous member at on Ptr[Int32]; available: address, as_const, equals, read, to_fn, to_string
// expect-error: MS2001 24:32 unknown or ambiguous member at on Ptr[Int32]; available: address, as_const, equals, read, to_fn, to_string
