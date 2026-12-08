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

fn offset_for_c(dst, src Ptr[Int32]) Void {
	void memcpy(dst.at(1), src.at(2), 4)
}
// expect-error: MS3000 8:14 Ptr.at is not available here: copy C memory out with `p.copy(count)`, keep memory you write in a `CMemory`, or let a C function do the write; to start a buffer at an offset, pass `bytes_ptr(data.view(start, end))`
// expect-error: MS3000 12:7 Ptr.write is not available here: copy C memory out with `p.copy(count)`, keep memory you write in a `CMemory`, or let a C function do the write; to start a buffer at an offset, pass `bytes_ptr(data.view(start, end))`
// expect-error: MS3000 16:12 CMemory[T] is opaque outside @std/c.ms: it cannot be constructed here; use the functions @std/c.ms exports
// expect-error: MS3000 20:21 Ptr.at is not available here: copy C memory out with `p.copy(count)`, keep memory you write in a `CMemory`, or let a C function do the write; to start a buffer at an offset, pass `bytes_ptr(data.view(start, end))`
// expect-error: MS3000 20:32 Ptr.at is not available here: copy C memory out with `p.copy(count)`, keep memory you write in a `CMemory`, or let a C function do the write; to start a buffer at an offset, pass `bytes_ptr(data.view(start, end))`
