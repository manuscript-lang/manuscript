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
	Diagnostic from "@syntax/span.ms",
)

// Per-local ownership state lattice (monotonic under join).
export OWN_UNINIT UInt8 := 0
export OWN_LIVE UInt8 := 1
export OWN_MOVED UInt8 := 2
export OWN_MAYBE_MOVED UInt8 := 3

// Copyable scalar types never transfer ownership or require runtime drops.
export fn is_copy_type(ty UInt32) Bool {
	if (
		ty == TY_ERROR
		or ty == TY_NEVER
		or ty == TY_VOID
		or ty == TY_BOOL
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
	// Place tree from `compiler/flow`: indices `0..locals` are locals (`NO_PLACE`),
	// indices `>= locals` are field places `(place_parent[p], place_field[p])`.
	place_parent List[UInt32] = []
	place_field List[UInt32] = []
}

export type OwnResult {
	funcs List[FnOwnFacts]
	diags List[Diagnostic]
	// By function id: whether a call may park the task or post a fault.
	parks List[Bool] = []
}
