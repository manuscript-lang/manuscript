// Reads and places of a List receiver.
import (
	Checker from "./check_state.ms",
	HIR_NONE, HK_LOCAL_ADDR, HK_LOCAL_GET from "./hir.ms",
	Span from "@syntax/span.ms",
)

// A read of the list being mutated: its local, or the place expression when it is a
// path.
export fn list_read(
	var cx Checker,
	recv_local,
	recv_val,
	rty UInt32,
	move span Span,
) UInt32 {
	if recv_local == HIR_NONE { return recv_val }
	return cx.hir.add_node(HK_LOCAL_GET, rty, recv_local, 0, span)
}

// The address of the list being mutated.
export fn list_place(
	var cx Checker,
	recv_local,
	ptr_h,
	rty UInt32,
	move span Span,
) UInt32 {
	if recv_local == HIR_NONE { return ptr_h }
	return cx.hir.add_node(HK_LOCAL_ADDR, rty, recv_local, 0, span)
}
