// Which functions may park their task. A cancelled task leaves a function at the call
// that parks or faults, so only the calls to these functions are followed by a test of
// the task's
// `unwinding` byte (design/proposals/ms1-cancel-unwinding.md, self-hosted-unwinding.md).
// A native does unless the table marks it `leaf`, and so does a function with a checked
// operation or an index; a function that calls none of those does not. An indirect or
// interface call has no known target and counts as parking.
import (
	root_at, roots_by_file from "@hir/func_roots.ms",
	HK_ADD_CHECKED,
	HK_BYTES_VIEW,
	HK_CALL,
	HK_DIV_CHECKED,
	HK_IFACE_CALL,
	HK_INDIRECT_CALL,
	HK_LIST_ELEM_ADDR,
	HK_LIST_GET,
	HK_LIST_INSERT,
	HK_LIST_JOIN,
	HK_LIST_REMOVE,
	HK_LIST_REPEAT,
	HK_LIST_SET,
	HK_LIST_SORT_CMP,
	HK_LIST_SPLICE,
	HK_MAP_ELEM_ADDR,
	HK_MAP_UPDATE,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_STR_CONCAT,
	HK_STR_LOWER,
	HK_STR_REPEAT,
	HK_STR_REPLACE,
	HK_STR_SCALAR_AT,
	HK_STR_SPLIT,
	HK_STR_VIEW,
	HK_SUB_CHECKED,
	HirModule from "@hir/hir.ms",
	native_sigs from "@natives/native_sigs.ms",
)

// The HIR nodes that fault or invoke an unknown callback on their own: a checked
// operation, an index, a bounds-checked view or scalar access, a string or list builder
// past its size limit, or a higher-order sort/update callback posts a fault or parks
// and leaves its function at once, so the function counts as one that may park/fault
// and its callers test after the call.
fn faults_alone(tag UInt8) Bool {
	return (
		tag == HK_NEG_CHECKED or tag == HK_ADD_CHECKED or tag == HK_SUB_CHECKED
		or tag == HK_MUL_CHECKED or tag == HK_DIV_CHECKED or tag == HK_MOD_CHECKED
		or tag == HK_LIST_GET or tag == HK_LIST_SET or tag == HK_LIST_ELEM_ADDR
		or tag == HK_MAP_ELEM_ADDR or tag == HK_LIST_INSERT or tag == HK_LIST_REMOVE
		or tag == HK_LIST_SPLICE or tag == HK_LIST_SORT_CMP or tag == HK_MAP_UPDATE
		or tag == HK_STR_CONCAT or tag == HK_STR_REPEAT or tag == HK_STR_REPLACE
		or tag == HK_STR_SPLIT or tag == HK_STR_LOWER or tag == HK_STR_VIEW
		or tag == HK_STR_SCALAR_AT or tag == HK_BYTES_VIEW or tag == HK_LIST_JOIN
		or tag == HK_LIST_REPEAT
	)
}

// For each function of `hir` by id, whether a call to it may park the task or post a
// fault. A native does unless the table marks it `leaf`, as in C: many post a fault
// (a slice out of range, a list index) and which ones is not kept apart from the rest.
export fn parking_funcs(hir &HirModule) List[Bool] {
	var parking_natives = Set[String]()
	for sig in native_sigs() {
		if not sig.leaf {
			parking_natives.add(sig.name.clone())
		}
	}

	var parks = hir.funcs.map(f => f.is_extern and parking_natives.contains(f.name))
	var files = hir.source_files.length()
	for f in hir.funcs {
		if f.span.file.to_int() >= files.to_int_wrapping() {
			files = (f.span.file.to_int() + 1).to_uint64_wrapping()
		}
	}

	roots := roots_by_file(hir, files.to_int_wrapping())
	func_holder := hir.funcs.map(
		f => if f.is_extern {
			-1
		} else {
			root_at(roots, f.span.file.to_int(), f.span.start.to_int())
		}
	)
	var call_holders = List[Int]()
	var call_callees = List[Int]()

	for n in 1..hir.tags.length().to_int_wrapping() {
		tag := hir.tags[n]

		if faults_alone(tag) or tag == HK_INDIRECT_CALL or tag == HK_IFACE_CALL {
			h := root_at(roots, hir.spans[n].file.to_int(), hir.spans[n].start.to_int())
			if h >= 0 { parks[h.to_uint64_wrapping()] = true }
			continue
		}

		if tag == HK_CALL {
			h := root_at(roots, hir.spans[n].file.to_int(), hir.spans[n].start.to_int())
			if h < 0 or parks[h] { continue }

			callee := hir.a[n].to_int()
			callee_root := func_holder[callee]

			if parks[callee] or (callee_root >= 0 and parks[callee_root]) {
				parks[h.to_uint64_wrapping()] = true
			} else {
				call_holders.append(h)
				call_callees.append(callee)
			}
		}
	}

	var changed = true

	while changed {
		changed = false

		for i in 0..call_holders.length().to_int_wrapping() {
			h := call_holders[i]
			if parks[h] { continue }

			callee := call_callees[i]
			callee_root := func_holder[callee]

			if parks[callee] or (callee_root >= 0 and parks[callee_root]) {
				parks[h.to_uint64_wrapping()] = true
				changed = true
			}
		}
	}

	return (0..parks.length().to_int_wrapping()).map(
		f => parks[f] or (func_holder[f] >= 0 and parks[func_holder[f]])
	)
}
