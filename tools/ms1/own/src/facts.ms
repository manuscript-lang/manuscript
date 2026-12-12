// Ownership lattice and drop-elaboration facts for canonical HIR.
import (
	TY_BOOL,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT8,
	TY_NEVER,
	TY_NULL,
	TY_UINT64,
	TY_VOID,
	is_nullable_ty,
	nullable_inner from "@hir/types.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

// Per-local ownership state lattice (monotonic under join).
export OWN_UNINIT UInt8 := 0
export OWN_LIVE UInt8 := 1
export OWN_MOVED UInt8 := 2
export OWN_MAYBE_MOVED UInt8 := 3

// Copyable scalar types never transfer ownership or require runtime drops.
export fn is_copy_type(ty UInt32) Bool {
	if (
		ty == TY_ERROR or ty == TY_NEVER or ty == TY_VOID or ty == TY_BOOL
		or ty == TY_NULL
	) {
		return true
	}
	if ty == TY_INT or (ty >= TY_INT8 and ty <= TY_UINT64) { return true }
	if ty == TY_FLOAT32 or ty == TY_FLOAT64 { return true }
	if is_nullable_ty(ty) { return is_copy_type(nullable_inner(ty)) }

	return false
}

// Least upper bound of two ownership states at a CFG join point.
export fn join_state(a, b UInt8) UInt8 {
	if a == b { return a }
	if a == OWN_UNINIT and b == OWN_MOVED { return OWN_UNINIT }
	if b == OWN_UNINIT and a == OWN_MOVED { return OWN_UNINIT }

	return OWN_MAYBE_MOVED
}

// Drop action emitted by ownership elaboration for MIR lowering.
export type DropSite {
	hir_node, local_id UInt32
	conditional Bool
}

// Per-function ownership & drop elaboration summary.
export type FnOwnFacts {
	fn_id UInt32
	exit_drops List[DropSite]
	overwrite_drops List[DropSite]
	needs_drop_flag List[Bool]
	move_nodes List[UInt32] = []
	skip_closes List[UInt32] = []
	cond_closes Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	owner_locals List[Bool] = []
	// What a call that may park closes when its task is cancelled, by the call node:
	// the locals live there, as a `return` there would close them.
	unwind_drops List[DropSite] = []
	// The calls that may park, which are tested even when nothing is live to close.
	unwind_nodes List[UInt32] = []
	// The fresh values used in place: each dies with its statement.
	temp_nodes List[UInt32] = []
	// The consumers that keep a copy of a value that stays with its owner.
	copy_nodes List[UInt32] = []
	// `HK_IFACE_BOX` nodes that own their concrete payload (drop/close + free).
	owned_boxes Set[UInt32] = Set[UInt32]()
	// `HK_CLOSURE` nodes that own their captured fields (drop/close + free).
	owned_closures Set[UInt32] = Set[UInt32]()
	// `HK_FIELD_GET` nodes that move a non-copy field out of a fresh struct temporary.
	temp_field_moves Set[UInt32] = Set[UInt32]()
	// Place tree from `tools/ms1/flow`: indices `0..locals` are locals (`NO_PLACE`),
	// indices `>= locals` are field places `(place_parent[p], place_field[p])`.
	place_parent List[UInt32] = []
	place_field List[UInt32] = []
	move_targets Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// Borrowed-Ok `Result` (`&T!`) temporaries and locals whose `Err` payload is owned
	// and must be dropped when `not is_ok` without dropping the borrowed `Ok` branch.
	err_only_temps Set[UInt32] = Set[UInt32]()
	err_only_locals Set[UInt32] = Set[UInt32]()
}

export type OwnResult {
	funcs List[FnOwnFacts]
	diags List[Diagnostic]
	// By function id: whether a call may park the task or post a fault.
	parks List[Bool] = []
}

fn is_ident_byte(b UInt8) Bool => (
	(b >= 97 and b <= 122) or (b >= 65 and b <= 90) or (b >= 48 and b <= 57) or b == 95
)

// Finds the span of parameter `pname` inside `fn_span`'s parameter list, falling
// back to `fn_span` when source text is unavailable.
export fn param_span(sources &List[String], fn_span &Span, pname &String) Span {
	file_idx := fn_span.file.to_int()
	if file_idx >= sources.length().to_int_wrapping() or pname.is_empty() {
		return fn_span.clone()
	}

	src := sources[file_idx]
	bytes := src.view_bytes()
	n := bytes.length()
	var i = fn_span.start.to_int()
	if i < 0 or i >= n.to_int_wrapping() { return fn_span.clone() }

	// Advance to the opening '(' of the parameter list.
	while i < n.to_int_wrapping() and bytes[i] != 40 and bytes[i] != 123 { i += 1 }
	if i >= n.to_int_wrapping() or bytes[i] != 40 { return fn_span.clone() }

	i += 1

	pbytes := pname.view_bytes()
	plen := pbytes.length()
	var depth = 1

	while i < n.to_int_wrapping() and depth > 0 {
		ch := bytes[i]

		if ch == 40 {
			depth += 1
			i += 1
			continue
		}

		if ch == 41 {
			depth -= 1
			i += 1
			continue
		}

		if depth == 1 and i + plen.to_int_wrapping() <= n.to_int_wrapping() {
			prev_ok := i == 0 or not is_ident_byte(bytes[i - 1])
			next_ok := (
				i + plen.to_int_wrapping() == n.to_int_wrapping()
				or not is_ident_byte(bytes[i + plen.to_int_wrapping()])
			)

			if prev_ok and next_ok {
				var matched = true

				for k in 0..plen {
					if bytes[i + k.to_int_wrapping()] != pbytes[k] {
						matched = false
						break
					}
				}

				if matched {
					return Span(
						file: fn_span.file, start: i.to_uint32() or fn_span.start,
						end: (i + plen.to_int_wrapping()).to_uint32() or fn_span.end
					)
				}
			}
		}

		i += 1
	}

	return fn_span.clone()
}
