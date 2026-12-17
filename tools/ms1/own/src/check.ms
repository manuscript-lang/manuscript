// CFG-style forward ownership dataflow and drop elaboration over canonical HIR.
// Enforces Manuscript's one-owner model (use-after-move, loop-carried move,
// branch-conditional drop flags, and overwrite drops on `var` reassignment).
import (
	Promise, promise from "@std/concurrency/promise.ms",

	plan_drops from "./drops.ms",
	FnOwnFacts, OWN_LIVE, OWN_MAYBE_MOVED, OWN_MOVED, OWN_UNINIT, OwnResult, join_state,
	param_span from "./facts.ms",
	ClosureChange, capture_changes, captures_called, check_moves, closure_captures,
	closure_mutated_locals, is_bound_method, is_promise_call,
	unwrap_local from "./moves.ms",
	parking_funcs from "./park.ms",
	type_copies from "@flow/copies.ms",
	analyze from "@flow/facts.ms",
	ENV_SELF, FlowContext, build_with_context, captures_changed,
	flow_context_new from "@flow/flow.ms",
	taken_fn_params from "@hir/check_state.ms",
	HIR_NONE, HK_ADD_CHECKED, HK_AND, HK_BLOCK, HK_BREAK, HK_BYTES_VIEW, HK_CALL,
	HK_CAST, HK_CLOSURE, HK_CMP_EQ, HK_CMP_GE, HK_CMP_GT, HK_CMP_LE, HK_CMP_LT,
	HK_CMP_NE, HK_CONTINUE, HK_DIV_CHECKED, HK_ENUM_FIELD, HK_ENUM_INIT, HK_ENUM_TAG,
	HK_EXPR_STMT, HK_FIELD_ADDR, HK_FIELD_GET, HK_FIELD_SET, HK_FLOAT_TO_STR,
	HK_FOR_LIST, HK_FOR_RANGE, HK_IF, HK_IFACE_BOX, HK_IFACE_TO_STRING,
	HK_INDIRECT_CALL, HK_INLINE_SCOPE, HK_INT_LIT, HK_INT_TO_STR, HK_IS_NOT_NULL,
	HK_LIST_APPEND, HK_LIST_CLEAR, HK_LIST_CLONE, HK_LIST_ELEM_ADDR, HK_LIST_EXTEND,
	HK_LIST_GET, HK_LIST_GET_OPT, HK_LIST_JOIN, HK_LIST_LEN, HK_LIST_LIT, HK_LIST_MAP,
	HK_LIST_POP, HK_LIST_REMOVE, HK_LIST_REPEAT, HK_LIST_SET, HK_LIST_SORT_CMP,
	HK_LOCAL_ADDR, HK_LOCAL_DEF, HK_LOCAL_GET, HK_LOCAL_SET, HK_MAP_CLEAR, HK_MAP_CLONE,
	HK_MAP_CONTAINS, HK_MAP_ELEM_ADDR, HK_MAP_ENTRIES, HK_MAP_GET, HK_MAP_KEYS,
	HK_MAP_LEN, HK_MAP_REMOVE, HK_MAP_SET, HK_MAP_UPDATE, HK_MAP_VALUES, HK_MATCH,
	HK_MOD_CHECKED, HK_MUL_CHECKED, HK_NEG_CHECKED, HK_NOT, HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP, HK_NULLABLE_WRAP, HK_OR, HK_PRINT, HK_PTR_STORE, HK_RES_ERR,
	HK_RES_OK, HK_RES_UNWRAP_OK, HK_RETURN, HK_STRUCT_INIT, HK_STR_CLONE, HK_STR_CONCAT,
	HK_STR_CONTAINS, HK_STR_ENDS_WITH, HK_STR_EQ, HK_STR_INDEX_OF, HK_STR_IS_EMPTY,
	HK_STR_LAST_INDEX_OF, HK_STR_LEN, HK_STR_LINES, HK_STR_LIT, HK_STR_LOWER,
	HK_STR_REPEAT, HK_STR_SCALAR_LEN, HK_STR_SCALAR_TEXT, HK_STR_SLICE, HK_STR_SPLIT,
	HK_STR_STARTS_WITH, HK_STR_TRIM, HK_STR_VIEW, HK_STR_VIEW_BYTES, HK_SUB_CHECKED,
	HK_TRY, HK_VALUE_CLONE, HK_WHILE, HK_WRITEBACK, HirFunc,
	HirModule from "@hir/hir.ms",
	declared_name from "@hir/type_show.ms",
	TY_BYTES, TY_NEVER, TY_STRING, is_fn_ty, is_list_ty, is_map_ty, is_nullable_ty,
	is_result_ty, is_set_ty, is_struct_ty, list_idx, nullable_inner,
	struct_idx from "@hir/types.ms",
	LineTable from "@syntax/diag.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

type ClosureFacts {
	mutates Map[UInt32, List[UInt32]] = Map[UInt32, List[UInt32]]()
	calls_env Map[UInt32, List[UInt32]] = Map[UInt32, List[UInt32]]()
	changes Map[UInt32, List[ClosureChange]] = Map[UInt32, List[ClosureChange]]()
}

type OwnChecker {
	hir &HirModule
	// The nodes of `hir` that an explicit `.clone()` copies.
	cloned &List[Bool]
	// The record types with a `close` method, by struct index.
	resources &List[Bool]
	tables &List[LineTable]
	sources &List[String]
	func &HirFunc
	cf &ClosureFacts
	state List[UInt8]
	diags List[Diagnostic]
	// The node that last moved each local, and the line tables of the modules (by
	// file).
	moved_at List[UInt32]
	// Parameters the caller keeps: borrowed, not `var`. Handing one on as an owner is
	// an error.
	views List[Bool]
	// The local that owns the value each local names: itself, or the owner it views.
	root List[Int]
	// Where each local was bound to a bare name, and the node that moved or changed its
	// owner since (HIR_NONE while the view is intact).
	bound_at List[UInt32]
	broken List[UInt32]
	broke_by_move List[Bool]
	// The visit count at each local's last use, from a first pass over the function:
	// the second pass knows whether a value is still used after a given point.
	seen List[Int]
	last_use List[Int]
	loop_end Map[UInt32, Int]
	ends Map[UInt32, Int]
	// The locals a closure body takes from its environment, and the closure node when
	// this function is a closure body.
	captured List[Bool] = []
	closure_at UInt32 = HIR_NONE
	// The block depth each local is declared at (parameters: 0), and its definition.
	scope List[Int] = []
	def_at List[UInt32] = []
	depth Int = 0
	// Locals that borrow an entry in place (`if var v = place[key]?`), and the place
	// each entry probe reads.
	// The visit count at each field path's last read and at each local's last whole use
	// (a use that is not the start of a field path), likewise from the first pass.
	field_seen Map[String, Int] = Map[String, Int]()
	field_last Map[String, Int] = Map[String, Int]()
	// Every visit count at which a field path is read, and the visit count where each
	// block ends in its `return`, from the first pass: a field read after the `return`
	// the current statement leads to is on another path.
	field_uses Map[String, List[Int]] = Map[String, List[Int]]()
	field_uses_prev Map[String, List[Int]] = Map[String, List[Int]]()
	whole_uses Map[Int, List[Int]] = Map[Int, List[Int]]()
	whole_uses_prev Map[Int, List[Int]] = Map[Int, List[Int]]()
	block_exit Map[UInt32, Int] = Map[UInt32, Int]()
	block_exit_prev Map[UInt32, Int] = Map[UInt32, Int]()
	exit_clock Int = -1
	// After a `break` the reads past the end of the loop are reachable again.
	exit_resume Int = -1
	whole_seen List[Int] = []
	whole_last List[Int] = []
	in_field Bool = false
	// Checking a close at the end of a scope: it is no use of the value for later-use
	// questions.
	closing Bool = false
	// The visit count at each local's last use by its own name, this pass and the
	// first.
	seen_by List[Int] = []
	last_by List[Int] = []
	// The local whose assignment is being checked: its old value is gone after it.
	reassigning Int = -1
	// The owner of the list each loop item came from, else -1.
	item_src List[Int] = []
	mutable List[Bool] = []
	// For a closure body: the env field each local reads.
	env_field List[Int] = []
	// The local each closure value is bound to, by local.
	closure_of List[UInt32] = []
	probe_of List[Int] = []
	// Whether the value of a `return` is being checked: nothing after it runs.
	returning Bool = false
	// Loop items over a list someone else owns: not owners of what they hold.
	item_of_local List[Bool] = []
	reported_result, unreachable Bool = false
	clock Int = 0
	// The statement being checked: a change is reported at its start.
	stmt UInt32 = HIR_NONE
	loop_depths List[Int] = []
	// For locals holding a list of look-records: whether appended elements look at a
	// `hold` param and/or at a non-held local.
	list_has_held List[Bool] = []
	list_has_owned List[Bool] = []
	// Nodes already reported by `check_try` / `var_takes` so `check_moves` does not
	// emit a duplicate diagnostic on the same site.
	reported_try Set[UInt32] = Set[UInt32]()
	reported_held Set[UInt32] = Set[UInt32]()
	reported_loop_mut Set[UInt32] = Set[UInt32]()
	// Enclosing `for x in xs` loops: owner local, loop node, and nesting depth.
	active_loops List[Int] = []
	active_loop_nodes List[UInt32] = []
	active_loop_depths List[Int] = []
	active_loop_fields List[Int] = []
	active_loop_items List[Int] = []
	// Per active loop: it iterates only the keys of a map (`m.keys()`).
	active_loop_keys List[Bool] = []
	// Whether the current statement is followed by `break` or `return` in its block.
	stmt_exits_break, stmt_exits_return Bool = false
	// `var` locals initialized from a `&`-returning call that hold a view rather than owning.
	view_vars Set[UInt32] = Set[UInt32]()
	borrowed_return_node, owned_return_node UInt32 = HIR_NONE
	borrowed_return_is_hold Bool = false
	extra_roots Map[Int, List[Int]] = Map[Int, List[Int]]()
	move_diags List[Diagnostic] = []
}

fn is_binary_check_tag(tag UInt8) Bool {
	return (
		tag == HK_ADD_CHECKED or tag == HK_SUB_CHECKED or tag == HK_MUL_CHECKED
		or tag == HK_DIV_CHECKED or tag == HK_MOD_CHECKED or tag == HK_CMP_EQ
		or tag == HK_CMP_NE or tag == HK_CMP_LT or tag == HK_CMP_LE or tag == HK_CMP_GT
		or tag == HK_CMP_GE or tag == HK_AND or tag == HK_OR
	)
}

// Only the diagnostic list changes; the analysis context stays borrowed read-only.
fn record_error(
	hir &HirModule, var diags &List[Diagnostic], node UInt32, msg String
) Void {
	diags.append(Diagnostic(
		phase: "ownership", span: hir.span(node).clone(), message: msg, code: "MS3000"
	))
}

// `line:column` of `node`, or empty when the module's line table is not at hand.
fn where(hir &HirModule, tables &List[LineTable], node UInt32) String {
	span := hir.span(node)
	file := span.file.to_int()
	if file >= tables.length().to_int_wrapping() { return "" }

	at := tables[file].line_col(span.start)
	return f"{at.line}:{at.column}"
}

fn where_span(tables &List[LineTable], span &Span) String {
	file := span.file.to_int()
	if file >= tables.length().to_int_wrapping() { return "" }

	at := tables[file].line_col(span.start)
	return f"{at.line}:{at.column}"
}

// The views of `owner` (other than `except`) cannot be read after `node` moved or
// changed it.
fn var OwnChecker.break_views(owner, except Int, node UInt32, by_move Bool) Void {
	for i in 0..self.root.length().to_int_wrapping() {
		if i == owner or i == except { continue }

		if self.root[i] != owner {
			extras := self.extra_roots.get(i)
			if extras == null or not extras.contains(owner) { continue }
		}

		if self.broken[i] != HIR_NONE { continue }

		self.broken[i.to_uint64_wrapping()] = node
		self.broke_by_move[i.to_uint64_wrapping()] = by_move
	}
}

// Whether the first pass saw `owner` used after the current point.
fn OwnChecker.used_later(owner Int) Bool => (
	not self.returning and owner < self.last_use.length().to_int_wrapping()
	and self.last_use[owner] > self.clock
)

// Whether `local` is a parameter the caller keeps: it is borrowed, so a binding of it
// is only ever a view.
fn OwnChecker.borrowed_param(local Int) Bool {
	return (
		local < self.func.param_names.length().to_int_wrapping()
		and local < self.func.param_modes.length().to_int_wrapping()
		and self.func.param_modes[local] != 1
	)
}

// Whether `local` is, or looks at, a `hold` parameter, which outlives the call.
fn OwnChecker.holds_param(local Int) Bool {
	return (
		local < self.func.param_modes.length().to_int_wrapping()
		and local < self.func.param_names.length().to_int_wrapping()
		and self.func.param_modes[local] == 2
	)
}

// An interface value is a view of what it wraps, so it may stand for a part.
fn OwnChecker.is_iface(ty UInt32) Bool => (
	is_struct_ty(ty) and self.hir.structs[struct_idx(ty)].is_iface
)

// Scalars, and enums whose cases carry nothing, copy.
fn OwnChecker.copies(ty UInt32) Bool {
	return type_copies(self.hir, ty) and not self.holds_resource(ty)
}

// Whether the value `owner` names is still used after now under another name than
// `except` (the owner's own, or another view of it).
fn OwnChecker.used_later_other(owner, except Int) Bool {
	if self.returning or self.last_by.is_empty() { return false }

	for l in 0..self.last_by.length().to_int_wrapping() {
		if l == except { continue }
		if l != owner and self.root[l] != owner { continue }
		if self.last_by[l] > self.clock { return true }
	}

	return false
}

fn var OwnChecker.use_local(node, local_id UInt32, is_move Bool) Void {
	if local_id.to_int() >= self.state.length().to_int_wrapping() { return }

	idx := self.root[local_id.to_int()]
	lo := local_id.to_int()

	if not self.closing {
		self.seen[idx.to_uint64_wrapping()] = self.clock
		self.seen_by[lo.to_uint64_wrapping()] = self.clock
	}

	if not self.in_field and not self.closing {
		self.whole_seen[idx.to_uint64_wrapping()] = self.clock

		var uses = (self.whole_uses.get(idx) or List[Int]()).clone()
		uses.append(self.clock)
		self.whole_uses[idx] = uses
	}

	if self.broken[lo] != HIR_NONE {
		self.broken[lo.to_uint64_wrapping()] = HIR_NONE
		return
	}

	ty := self.func.local_types[idx]
	if self.copies(ty) { return }

	st := self.state[idx]

	if st == OWN_MOVED or st == OWN_MAYBE_MOVED {
		self.state[idx.to_uint64_wrapping()] = OWN_LIVE
		return
	}

	if is_move {
		self.break_views(idx, lo, node, true)
		self.state[idx.to_uint64_wrapping()] = OWN_MOVED
		self.moved_at[idx.to_uint64_wrapping()] = node
	}
}

// A record built with a `&` field, or the `&` result of a call, looks at the local it
// was given: `lid` names that value's owner. Returns false when nothing is looked at.
fn var OwnChecker.bind_looking(lid, rhs, stmt UInt32) Bool {
	if self.cloned[rhs.to_int()] { return false }

	ex := self.hir.rhs(rhs).to_int()
	var source = -1
	var at = 0
	argc := self.hir.extra[ex].to_int()

	if self.hir.tag(rhs) == HK_STRUCT_INIT {
		if not self.holds_look(self.hir.ty(rhs)) { return false }

		looks := self.hir.structs[struct_idx(self.hir.ty(rhs))].field_borrows

		for i in 0..argc {
			arg := self.hir.extra[ex + 1 + i]

			if (
				i < looks.length().to_int_wrapping() and looks[i]
				and self.hir.tag(arg) == HK_LOCAL_GET and source < 0
			) {
				source = self.hir.lhs(arg).to_int()
				at = i
			}
		}
	} else {
		callee := self.hir.lhs(rhs).to_int()
		if callee >= self.hir.funcs.length().to_int_wrapping() { return false }

		borrows := self.hir.funcs[callee].ret_borrow
		if not borrows and not self.holds_look(self.hir.funcs[callee].ret_type) {
			return false
		}

		held_modes := self.hir.funcs[callee].param_modes
		var extra = List[Int]()

		for i in 0..argc {
			arg := self.hir.extra[ex + 1 + i]
			pr := self.path_root(arg)
			held := (
				borrows
				or (i < held_modes.length().to_int_wrapping() and held_modes[i] == 2)
			)

			if pr >= 0 and held and not self.copies(self.hir.ty(arg)) {
				if source < 0 {
					source = pr
					at = i
				} else if pr < self.root.length().to_int_wrapping() {
					er := self.root[pr]
					if er != self.root[source] and not extra.contains(er) {
						extra.append(er)
					}
				}
			}
		}

		if not extra.is_empty() {
			self.extra_roots[lid.to_int()] = extra
		}
		if source < 0 and borrows and argc >= 1 {
			self.note_part_of_closing_temporary(rhs, callee, self.hir.extra[ex + 1])
		}
	}

	if source < 0 or source >= self.root.length().to_int_wrapping() { return false }

	var modes = List[UInt32]()
	if self.hir.tag(rhs) == HK_CALL {
		modes = self.hir.funcs[self.hir.lhs(rhs).to_int()].param_modes.clone()
	}

	var struct_looks = List[Bool]()
	if self.hir.tag(rhs) == HK_STRUCT_INIT {
		struct_looks = (
			self
			.hir
			.structs[struct_idx(self.hir.ty(rhs))]
			.field_borrows
			.clone()
		)
	}

	for i in 0..argc {
		takes := if self.hir.tag(rhs) == HK_STRUCT_INIT {
			i >= struct_looks.length().to_int_wrapping() or not struct_looks[i]
		} else {
			i < modes.length().to_int_wrapping() and modes[i] == 1
		}
		if i != at {
			self.check_expr(self.hir.extra[ex + 1 + i], takes)
		}
	}

	self.use_local(rhs, source.to_uint32() or 0, false)
	self.root[lid.to_int().to_uint64_wrapping()] = self.root[source]
	self.bound_at[lid.to_int().to_uint64_wrapping()] = stmt
	self.broken[lid.to_int().to_uint64_wrapping()] = HIR_NONE
	self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
	return true
}

// The local whose value `value` looks at (a record with a `&` field built from it), or
// -1; looks inside branches, list literals and enum cases are followed.
fn OwnChecker.looked_owner(value UInt32) Int {
	if value == HIR_NONE { return -1 }

	tag := self.hir.tag(value)

	if tag == HK_STRUCT_INIT {
		ex := self.hir.rhs(value).to_int()
		looks := if self.holds_look(self.hir.ty(value)) {
			self.hir.structs[struct_idx(self.hir.ty(value))].field_borrows.clone()
		} else {
			List[Bool]()
		}

		for i in 0..self.hir.extra[ex].to_int() {
			arg := self.hir.extra[ex + 1 + i]

			if i < looks.length().to_int_wrapping() and looks[i] {
				pr := self.path_root(arg)

				if pr >= 0 and pr < self.root.length().to_int_wrapping() {
					var r = self.root[pr]
					if (
						r < self.item_src.length().to_int_wrapping()
						and self.item_src[r] >= 0
					) {
						r = self.item_src[r]
					}
					if self.synthetic(r) and not self.synthetic(pr) {
						return pr
					}

					return r
				}
			}

			found := self.looked_owner(arg)
			if found >= 0 { return found }
		}

		return -1
	}

	if tag == HK_ENUM_INIT {
		ex := self.hir.rhs(value).to_int()

		for i in 0..self.hir.extra[ex + 1].to_int() {
			found := self.looked_owner(self.hir.extra[ex + 2 + i])
			if found >= 0 { return found }
		}

		return -1
	}

	if tag == HK_LIST_LIT {
		ex := self.hir.lhs(value).to_int()

		for i in 0..self.hir.extra[ex].to_int() {
			found := self.looked_owner(self.hir.extra[ex + 1 + i])
			if found >= 0 { return found }
		}

		return -1
	}

	if tag == HK_IF {
		ex := self.hir.rhs(value).to_int()
		found := self.looked_owner(self.hir.extra[ex])
		if found >= 0 { return found }

		return self.looked_owner(self.hir.extra[ex + 1])
	}

	if tag == HK_BLOCK {
		count := self.hir.rhs(value).to_int()
		if count == 0 { return -1 }

		return self.looked_owner(
			self.hir.extra[self.hir.lhs(value).to_int() + count - 1]
		)
	}

	if tag == HK_EXPR_STMT {
		return self.looked_owner(self.hir.lhs(value))
	}

	if tag == HK_MATCH {
		ex := self.hir.rhs(value).to_int()
		var at = ex + 1

		for _arm in 0..self.hir.extra[ex].to_int() {
			bc := self.hir.extra[at + 2].to_int()
			body := self.hir.extra[at + 3 + bc * 2]
			found := self.looked_owner(body)
			if found >= 0 { return found }

			at += 4 + bc * 2
		}
	}

	return -1
}

// `value` stored into `place` looks at a local of an inner block; the place is used
// after that block ends.
fn var OwnChecker.stores_look(place, value, node UInt32) Void {
	if place.to_int() >= self.root.length().to_int_wrapping() { return }

	owner := self.looked_owner(value)
	if (
		owner < 0 or owner >= self.scope.length().to_int_wrapping()
		or self.item_of_local[owner]
	) {
		return
	}

	target := place.to_int()
	held := self.root[target]

	if self.scope[owner] == self.scope[target] {
		if (
			self.holds_resource(self.func.local_types[target])
			and self.def_at[target] != HIR_NONE
			and self.def_at[owner] != HIR_NONE
			and self.hir.span(self.def_at[target]).start < self.hir.span(
				self.def_at[owner]
			).start
		) {
			name := self.func.local_names[owner]
			osp := self.func.local_spans.get(owner.to_uint32() or 0)
			var at = where(self.hir, self.tables, self.def_at[owner])
			if osp != null { at = where_span(self.tables, osp) }
			record_error(
				self.hir,
				self.diags,
				node,
				f"this stores a value that looks at `{name}` (bound at {at}) in a `Closeable` value declared earlier in the same block, so `{name}` would drop before `close()` runs; declare `{name}` before the `Closeable` holder, or store `.clone()` of the part you need",
			)
		}

		return
	}

	if self.scope[owner] == self.scope[held] { return }
	if self.scope[owner] < self.scope[held] { return }

	kept := (
		held < self.func.param_names.length().to_int_wrapping()
		or (
			held < self.last_use.length().to_int_wrapping()
			and (
				self.last_use[held] > self.clock
				or self.last_use[place.to_int()] > self.clock
			)
		)
	)
	if not kept or self.def_at[owner] == HIR_NONE { return }

	name := self.func.local_names[owner]
	osp := self.func.local_spans.get(owner.to_uint32() or 0)
	var at = where(self.hir, self.tables, self.def_at[owner])
	if osp != null { at = where_span(self.tables, osp) }
	record_error(
		self.hir,
		self.diags,
		node,
		f"this stores a value that looks at `{name}` (bound at {at}) in a place that is used after `{name}` ends; declare the owner before the place that holds the view, or store `.clone()` of the part you need",
	)
}

// `if var v = place[key]? { .. }` lowers to `probe := place[key]` and `v := probe!`: `v`
// borrows the entry of `place` in place, whatever its type, until the body ends.
fn var OwnChecker.bind_entry(lid, rhs, stmt UInt32) Bool {
	if self.func.local_names[lid.to_int()] == "__if_let" {
		tag := self.hir.tag(rhs)
		if tag != HK_MAP_GET and tag != HK_LIST_GET_OPT { return false }

		self.probe_of[lid.to_int().to_uint64_wrapping()] = self.path_root(
			self.hir.lhs(rhs)
		)
		return false
	}

	if (
		lid.to_int() < self.func.local_is_ptr.length().to_int_wrapping()
		and self.func.local_is_ptr[lid.to_int()]
	) {
		var cur = rhs
		var blk = HIR_NONE

		for _step in 0..8 {
			ct := self.hir.tag(cur)

			if ct == HK_INLINE_SCOPE {
				cur = self.hir.rhs(cur)
				continue
			}

			if ct == HK_BLOCK and self.hir.rhs(cur) > 0 {
				blk = cur

				bex := self.hir.lhs(cur).to_int()
				bcnt := self.hir.rhs(cur).to_int()
				cur = self.hir.extra[bex + bcnt - 1]
				continue
			}

			break
		}

		ctag := self.hir.tag(cur)

		if ctag == HK_MAP_ELEM_ADDR or ctag == HK_LIST_ELEM_ADDR {
			var container = self.hir.lhs(cur)

			if (
				self.hir.tag(container) == HK_LOCAL_GET
				or self.hir.tag(container) == HK_LOCAL_ADDR
			) {
				init_c := self.block_local_init(blk, self.hir.lhs(container))
				if init_c != HIR_NONE { container = init_c }
			}

			place := self.path_root(container)

			if place >= 0 and place < self.root.length().to_int_wrapping() {
				self.use_local(rhs, place.to_uint32() or 0, false)
				self.root[lid.to_int().to_uint64_wrapping()] = self.root[place]
				self.mutable[lid.to_int().to_uint64_wrapping()] = true
				self.views[lid.to_int().to_uint64_wrapping()] = true
				self.bound_at[lid.to_int().to_uint64_wrapping()] = stmt
				self.broken[lid.to_int().to_uint64_wrapping()] = HIR_NONE
				self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
				return true
			}
		}
	}

	if self.hir.tag(rhs) != HK_NULLABLE_UNWRAP { return false }

	probe := self.hir.lhs(rhs)
	if self.hir.tag(probe) != HK_LOCAL_GET { return false }

	place := self.probe_of[self.hir.lhs(probe).to_int()]
	if place < 0 { return false }

	self.use_local(rhs, place.to_uint32() or 0, false)
	self.root[lid.to_int().to_uint64_wrapping()] = self.root[place]
	self.mutable[lid.to_int().to_uint64_wrapping()] = true
	self.views[lid.to_int().to_uint64_wrapping()] = true
	self.bound_at[lid.to_int().to_uint64_wrapping()] = stmt
	self.broken[lid.to_int().to_uint64_wrapping()] = HIR_NONE
	self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
	return true
}

// A binding from a bare name views that value instead of taking it: `lid` names what
// `rhs` names. Returns false when `rhs` is anything else.
fn var OwnChecker.bind_view(lid, rhs, stmt UInt32, places Bool) Bool {
	if rhs == HIR_NONE or self.copies(self.func.local_types[lid.to_int()]) {
		return false
	}

	// Compiler temporaries (`__sd`, `__sk`) copy elements for sorting and the like:
	// only a bare name is a view for them.
	if self.synthetic(lid.to_int()) and self.hir.tag(rhs) != HK_LOCAL_GET {
		return false
	}

	if (
		places and not self.func.local_mut[lid.to_int()]
		and self.hir.tag(rhs) == HK_NULLABLE_WRAP
	) {
		inner := self.hir.lhs(rhs)
		if self.cloned[inner.to_int()] { return false }

		if self.bind_view(lid, inner, stmt, true) {
			self.views[lid.to_int().to_uint64_wrapping()] = true
			return true
		}

		return false
	}

	if places and self.hir.tag(rhs) == HK_IFACE_BOX {
		// `g Greeter := p` is an interface view of `p`: never an owner.
		inner := self.hir.lhs(rhs)
		if self.hir.tag(inner) != HK_LOCAL_GET or self.cloned[inner.to_int()] {
			return false
		}

		self.views[lid.to_int().to_uint64_wrapping()] = true
		return self.bind_view(lid, inner, stmt, false)
	}

	tag := self.hir.tag(rhs)
	if places and (tag == HK_STRUCT_INIT or tag == HK_CALL) {
		if self.bind_looking(lid, rhs, stmt) { return true }
	}

	if places and not self.cloned[rhs.to_int()] {
		vnode := self.unwrap_view_expr(rhs)
		vop := self.native_view_op(vnode)

		if not vop.is_empty() {
			source := self.path_root(self.native_view_src(vnode))

			if source >= 0 {
				roe_recv := self.block_first_temp_init(rhs, "__roe_")
				if roe_recv != HIR_NONE {
					void self.check_view_kept(roe_recv)
				}
				self.use_local(rhs, source.to_uint32() or 0, false)
				self.root[lid.to_int().to_uint64_wrapping()] = self.root[source]
				self.bound_at[lid.to_int().to_uint64_wrapping()] = stmt
				self.broken[lid.to_int().to_uint64_wrapping()] = HIR_NONE
				self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
				return true
			}
		}

		if (tag == HK_MAP_GET and not self.func.local_mut[lid.to_int()]) {
			source := self.path_root(self.hir.lhs(rhs))

			if source >= 0 {
				self.use_local(rhs, source.to_uint32() or 0, false)
				self.root[lid.to_int().to_uint64_wrapping()] = self.root[source]
				self.bound_at[lid.to_int().to_uint64_wrapping()] = stmt
				self.broken[lid.to_int().to_uint64_wrapping()] = HIR_NONE
				self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
				return true
			}
		}
	}

	if (
		tag != HK_LOCAL_GET
		and not (
			places and not self.func.local_mut[lid.to_int()]
			and (tag == HK_FIELD_GET or tag == HK_LIST_GET)
		)
	) {
		return false
	}

	// `.clone()` of a place answers the place; the copy is a new owner.
	if self.cloned[rhs.to_int()] { return false }

	// A name, or a field path of a name, is viewed in place.
	source := self.path_root(rhs)
	if source < 0 { return false }

	// A `var` that takes a name at its last use becomes the owner: the value moves.
	if (
		tag == HK_LOCAL_GET
		and self.func.local_mut[lid.to_int()]
		and self.root[source] == source
		and not self.views[source]
		and not (
			source < self.last_use.length().to_int_wrapping()
			and self.last_use[source] > self.clock + 1
		)
		and not self.borrowed_param(source)
	) {
		return false
	}

	self.use_local(rhs, source.to_uint32() or 0, false)
	self.root[lid.to_int().to_uint64_wrapping()] = self.root[source]

	// A `var` of an entry is a mutable view of it in place.
	if self.func.local_mut[lid.to_int()] and tag == HK_LIST_GET {
		self.views[lid.to_int().to_uint64_wrapping()] = true
	}
	self.bound_at[lid.to_int().to_uint64_wrapping()] = stmt
	self.broken[lid.to_int().to_uint64_wrapping()] = HIR_NONE
	self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
	return true
}

// A closure body reads each capture from a field of its `__env` parameter.
fn var OwnChecker.note_env_field(lid, rhs UInt32) Void {
	if self.closure_at == HIR_NONE or self.hir.tag(rhs) != HK_FIELD_GET { return }

	env := self.hir.lhs(rhs)
	if self.hir.tag(env) != HK_LOCAL_GET or self.hir.lhs(env) != 0 { return }

	self.env_field[lid.to_int().to_uint64_wrapping()] = self.hir.rhs(rhs).to_int()
}

fn OwnChecker.first_field_of(node UInt32) Int {
	var cur = node
	var field = -1

	while cur != HIR_NONE {
		tag := self.hir.tag(cur)

		if tag == HK_FIELD_GET or tag == HK_FIELD_ADDR {
			field = self.hir.rhs(cur).to_int()
			cur = self.hir.lhs(cur)
		} else if (
			tag == HK_LIST_GET or tag == HK_LIST_ELEM_ADDR or tag == HK_MAP_ELEM_ADDR
			or tag == HK_NULLABLE_UNWRAP or tag == HK_RES_UNWRAP_OK
		) {
			cur = self.hir.lhs(cur)
		} else if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
			return field
		} else {
			return -1
		}
	}

	return -1
}

// Reports a change or reassignment to a collection currently iterated by an enclosing
// `for`.
fn var OwnChecker.check_loop_mutate(
	idx Int, at_node UInt32, is_assign Bool, mut_field Int = -1,
	entry_value Bool = false
) Bool {
	if idx < 0 or idx >= self.root.length().to_int_wrapping() { return false }
	if self.stmt_exits_return or self.returning { return false }

	owner := self.root[idx]
	var i = self.active_loops.length()

	while i > 0 {
		i -= 1
		if self.active_loops[i] != owner { continue }
		if (
			mut_field >= 0 and i < self.active_loop_fields.length()
			and self.active_loop_fields[i] >= 0
			and self.active_loop_fields[i] != mut_field
		) {
			continue
		}

		// A loop over a map's keys reads key storage only: changing the value of a key
		// that is there (`entry_value`) leaves the keys alone.
		if (
			entry_value and i < self.active_loop_keys.length()
			and self.active_loop_keys[i]
		) {
			continue
		}

		if (
			self.stmt_exits_break
			and i < self.active_loop_depths.length()
			and self.active_loop_depths[
				i
			] == self.loop_depths.length().to_int_wrapping()
		) {
			item_dead := (
				i >= self.active_loop_items.length()
				or self.active_loop_items[i] < 0
				or self.active_loop_items[
					i
				] >= self.last_use.length().to_int_wrapping()
				or self.last_use[
					self.active_loop_items[i]
				] <= self.clock
			)
			if item_dead { continue }
		}

		verb := if is_assign { "reassign" } else { "change" }
		at := where(self.hir, self.tables, self.active_loop_nodes[i])
		var name = self.func.local_names[idx].clone()

		if not is_assign {
			var shown_at = self.expr_text(at_node)
			while shown_at.ends_with(")") and not shown_at.contains("(") {
				shown_at = shown_at.slice(0, shown_at.length() - 1)
			}
			if (
				not shown_at.is_empty() and shown_at.contains("[")
				and not shown_at.contains("=")
			) {
				name = shown_at
			}
		}

		record_error(
			self.hir,
			self.diags,
			at_node,
			f"cannot {verb} `{name}` while the loop at {at} iterates it; apply the change after the loop, or loop over a `.clone()` of it",
		)
		self.reported_loop_mut.add(self.hir.span(at_node).start)
		return true
	}

	return false
}

// `node` changes the value `local` names, which every other view of it cannot survive.
fn var OwnChecker.change(target, node UInt32) Void {
	if self.hir.tag(target) != HK_LOCAL_ADDR { return }

	idx := self.hir.lhs(target).to_int()
	if idx >= self.root.length().to_int_wrapping() { return }

	rep := if self.stmt == HIR_NONE { node } else { self.stmt }
	if self.check_loop_mutate(idx, rep, false) { return }

	self.break_views(self.root[idx], idx, rep, false)
}

// Whether a list element on the path of `id` is picked by a desugaring temporary.
fn OwnChecker.synthetic_index(id UInt32) Bool {
	tag := self.hir.tag(id)

	if tag == HK_LIST_GET {
		at := self.hir.rhs(id)
		if (
			self.hir.tag(at) == HK_LOCAL_GET
			and self.synthetic(self.hir.lhs(at).to_int())
		) {
			return true
		}
	}

	if tag == HK_FIELD_GET or tag == HK_LIST_GET or tag == HK_NULLABLE_UNWRAP {
		return self.synthetic_index(self.hir.lhs(id))
	}

	return false
}

// Whether `local` is a temporary made by desugaring.
fn OwnChecker.synthetic(local Int) Bool => (
	(
		local >= 0 and local < self.func.local_temp.length().to_int_wrapping()
		and self.func.local_temp[local]
	)
	or self.func.local_names[local].starts_with("__")
)

// The written form of a field path (`pair.first`) and the local it starts at, or an
// empty text when the path is not a plain name and fields.
fn OwnChecker.path_text(id UInt32) String {
	tag := self.hir.tag(id)
	if tag == HK_LOCAL_GET {
		return self.func.local_names[self.hir.lhs(id).to_int()].clone()
	}
	if tag == HK_NULLABLE_UNWRAP {
		return self.path_text(self.hir.lhs(id))
	}

	if tag == HK_LIST_GET {
		base := self.path_text(self.hir.lhs(id))
		at := self.hir.rhs(id)
		if base.is_empty() { return "" }
		if self.hir.tag(at) == HK_INT_LIT {
			return f"{base}[{self.hir.ints[self.hir.lhs(at).to_int()]}]"
		}
		if self.hir.tag(at) == HK_LOCAL_GET {
			return f"{base}[{self.func.local_names[self.hir.lhs(at).to_int()]}]"
		}

		sp := self.hir.span(id)
		file := sp.file.to_int()

		if file < self.sources.length().to_int_wrapping() {
			src := self.sources[file]
			s := sp.start.to_int()
			e := sp.end.to_int()
			if s >= 0 and e > s and e <= src.length().to_int_wrapping() {
				return src.slice(s.to_uint64_wrapping(), e.to_uint64_wrapping()).clone()
			}
		}

		return ""
	}

	if tag != HK_FIELD_GET { return "" }

	target := self.hir.lhs(id)
	base := self.path_text(target)
	ty := self.hir.ty(target)
	if base.is_empty() or not is_struct_ty(ty) { return "" }

	fields := self.hir.structs[struct_idx(ty)].field_names
	field := self.hir.rhs(id).to_int()
	if field >= fields.length().to_int_wrapping() { return "" }

	return f"{base}.{fields[field]}"
}

// The local a field path starts at, or -1.
fn OwnChecker.path_root(id UInt32) Int {
	tag := self.hir.tag(id)
	if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
		return self.hir.lhs(id).to_int()
	}
	if (
		tag == HK_FIELD_GET or tag == HK_FIELD_ADDR or tag == HK_LIST_GET
		or tag == HK_LIST_ELEM_ADDR or tag == HK_MAP_ELEM_ADDR
		or tag == HK_NULLABLE_UNWRAP
	) {
		return self.path_root(self.hir.lhs(id))
	}

	return -1
}

// Whether the field `id` reads is declared with a `&` type.
fn OwnChecker.looks_at(id UInt32) Bool {
	target := self.hir.lhs(id)
	ty := self.hir.ty(target)
	if not is_struct_ty(ty) { return false }

	looks := self.hir.structs[struct_idx(ty)].field_borrows
	field := self.hir.rhs(id).to_int()
	return field < looks.length().to_int_wrapping() and looks[field]
}

// Whether the local `owner` is used whole after the current visit, on a path the
// current statement can still reach (see `field_read_after`).
fn OwnChecker.whole_used_after(owner Int) Bool {
	if self.exit_clock < 0 {
		return (
			owner < self.whole_last.length().to_int_wrapping()
			and self.whole_last[owner] > self.clock
		)
	}

	uses := self.whole_uses_prev.get(owner) or List[Int]()
	return uses.any(c => self.reachable_after(c))
}

// Whether the visit `c`, after the current one, can run once the current statement
// is done.
fn OwnChecker.reachable_after(c Int) Bool {
	return (
		c > self.clock
		and (c <= self.exit_clock or (self.exit_resume >= 0 and c > self.exit_resume))
	)
}

// Whether the field path `key` is read after the current visit, on a path the
// current statement can still reach: inside a block that ends in `return` or `break`,
// only the reads up to it count (and, after a `break`, the reads past the loop).
fn OwnChecker.field_read_after(key &String) Bool {
	if self.exit_clock < 0 { return (self.field_last.get(key) or 0) > self.clock }

	uses := self.field_uses_prev.get(key) or List[Int]()
	return uses.any(c => self.reachable_after(c))
}

// A field of a value someone else owns, handed to a new owner, would be copied
// without a written `.clone()`.
fn var OwnChecker.field_handed_on(id UInt32) Void {
	if self.copies(self.hir.ty(id)) or self.cloned[id.to_int()] { return }

	root := self.path_root(id)
	if root < 0 or self.synthetic(root) { return }
	if self.synthetic_index(id) { return }

	path := self.path_text(id)
	if path.is_empty() { return }

	if self.hir.tag(id) == HK_FIELD_GET and self.looks_at(id) {
		record_error(
			self.hir,
			self.move_diags,
			id,
			f"`{path}` looks at a value its record does not own (the field is written `&`), so a new owner needs a copy; write `{path}.clone()` to copy it",
		)
		return
	}

	owner := self.root[root]
	ty := self.hir.ty(id)
	resource := is_struct_ty(ty) and self.resources[struct_idx(ty)]
	viewed := (
		self.views[owner] or (resource and owner != root and self.used_later(owner))
	)

	// Only a later use of this field, or of the whole record, keeps it from moving.
	later := (
		not self.returning and self.reassigning != root
		and (self.whole_used_after(owner) or self.field_read_after(f"{root}:{path}"))
	)
	var element = false
	var step_n = id

	while step_n != HIR_NONE {
		st := self.hir.tag(step_n)

		if st == HK_LIST_GET {
			element = true
			break
		}

		if st == HK_FIELD_GET {
			step_n = self.hir.lhs(step_n)
			continue
		}

		break
	}

	if resource and element {
		record_error(
			self.hir,
			self.move_diags,
			id,
			f"`{path}` belongs to `{self.func.local_names[root]}`, so a new owner would close it a second time; use it in place, or take it out with `pop`",
		)
		return
	}

	if resource and not viewed {
		is_move_param := (
			(owner == 0 and self.func.recv_move)
			or (
				owner < self.func.param_modes.length().to_int_wrapping()
				and self.func.param_modes[owner] == 1
			)
		)
		is_var_owner := (
			not is_move_param and owner < self.func.local_mut.length().to_int_wrapping()
			and self.func.local_mut[owner]
		)
		same_field_later := (
			not self.returning and self.reassigning != root
			and self.field_read_after(f"{root}:{path}")
		)
		if (is_var_owner and later) or same_field_later {
			record_error(
				self.hir,
				self.move_diags,
				id,
				f"`{path}` belongs to `{self.func.local_names[root]}`, so a new owner would close it a second time; use it in place, or use the field at the last use of the record to move it",
			)
		}
		return
	}

	if not viewed and later and owner == root {
		record_error(
			self.hir,
			self.move_diags,
			id,
			f"`{path}` belongs to `{self.func.local_names[root]}`, so a new owner would get a hidden copy; write `{path}.clone()` to copy it, or use the field at the last use of the record to move it",
		)
		return
	}

	if not viewed { return }

	if resource {
		record_error(
			self.hir,
			self.move_diags,
			id,
			f"`{path}` belongs to `{self.func.local_names[root]}`, so a new owner would close it a second time; use it in place",
		)
		return
	}

	record_error(
		self.hir,
		self.move_diags,
		id,
		f"`{path}` belongs to `{self.func.local_names[root]}`, so a new owner would get a hidden copy; write `{path}.clone()` to copy it",
	)
}

// Whether `rhs` reads a field of the closure environment (parameter 0).
fn OwnChecker.takes_from_env(rhs UInt32) Bool {
	if self.hir.tag(rhs) != HK_FIELD_GET { return false }

	env := self.hir.lhs(rhs)
	return self.hir.tag(env) == HK_LOCAL_GET and self.hir.lhs(env) == 0
}

// A closure returns a new value: a part of a captured value or of its own parameter
// needs a `.clone()`.
fn var OwnChecker.closure_result(value, report, item UInt32) Void {
	if self.copies(self.hir.ty(value)) or self.cloned[value.to_int()] { return }

	trimmed := self.hir.tag(value) == HK_STR_TRIM
	var base = value
	var parts = 0

	while (
		self.hir.tag(base) == HK_FIELD_GET or self.hir.tag(base) == HK_LIST_GET
		or self.hir.tag(base) == HK_STR_TRIM
	) {
		// A `&` field looks at a value its record does not own.
		if self.hir.tag(base) == HK_FIELD_GET and self.looks_at(base) { return }

		base = self.hir.lhs(base)
		parts += 1
	}

	if parts == 0 or self.hir.tag(base) != HK_LOCAL_GET { return }

	root := self.hir.lhs(base).to_int()
	if root >= self.captured.length().to_int_wrapping() { return }

	if self.captured[root] {
		record_error(
			self.hir,
			self.diags,
			report,
			"the closure's result is a part of a value it captures, but a closure returns a new value; return a `.clone()` of the part",
		)
		return
	}

	named := if item == HIR_NONE {
		root > 0 and root < self.func.param_names.length().to_int_wrapping()
	} else {
		root == item.to_int()
	}
	if not named { return }

	name := self.func.local_names[root]

	if trimmed and not self.func.ret_borrow {
		record_error(
			self.hir,
			self.diags,
			value,
			f"cannot return a view of `{name}`: a returned `String` is owned and a view only borrows `{name}`; copy it with `.clone()` after the view",
		)
		return
	}

	if (
		root < self.func.param_modes.length().to_int_wrapping()
		and self.func.param_modes[root] == 1
	) {
		return
	}

	if self.func.ret_borrow {
		if self.holds_param(root) { return }

		record_error(
			self.hir,
			self.diags,
			report,
			f"the closure's result is a part of `{name}`, which is not marked `hold`; mark the parameter `hold` or return a `.clone()` of the part",
		)
		return
	}

	record_error(
		self.hir,
		self.diags,
		report,
		f"the closure's result is a part of `{name}`, but a closure returns a new value; return a `.clone()` of the part",
	)
}

// Whether `id` names storage that keeps its value after a call (a local, field, or
// element): a `&` result borrowing a temporary leaves as that temporary's owner.
fn OwnChecker.is_named_place(id UInt32) Bool {
	tag := self.hir.tag(id)
	if (
		tag == HK_LOCAL_GET or tag == HK_FIELD_GET or tag == HK_LIST_GET
		or tag == HK_MAP_GET
	) {
		return true
	}
	if tag == HK_NULLABLE_UNWRAP {
		return self.is_named_place(self.hir.lhs(id))
	}

	return false
}

// `?` moves the error out of its operand: a borrowed Result, or a call whose result
// borrows a place, has to be copied first.
fn var OwnChecker.check_try(id UInt32, move_target Bool) Void {
	operand := self.hir.lhs(id)
	self.check_expr(operand, move_target)
	if self.func.ret_borrow { return }
	if self.copies(self.hir.ty(operand)) or self.cloned[operand.to_int()] { return }

	tag := self.hir.tag(operand)

	if tag == HK_LOCAL_GET {
		lo := self.hir.lhs(operand).to_int()
		if lo >= self.root.length().to_int_wrapping() { return }
		if not (self.views[self.root[lo]] or self.views[lo]) { return }

		name := self.func.local_names[lo]
		record_error(
			self.hir,
			self.diags,
			operand,
			f"`{name}` is a borrow, so `?` cannot move its error out; write `{name}.clone()?` to relay a copy, or take it from an owner",
		)
		self.reported_try.add(operand)
		return
	}

	if tag != HK_CALL { return }

	callee := self.hir.lhs(operand).to_int()
	if (
		callee >= self.hir.funcs.length().to_int_wrapping()
		or not self.hir.funcs[callee].ret_borrow
	) {
		return
	}

	var takes_result = false

	for pt in self.hir.funcs[callee].param_types {
		if is_result_ty(pt) {
			takes_result = true
			break
		}
	}

	if not takes_result { return }

	ex := self.hir.rhs(operand).to_int()
	argc := self.hir.extra[ex].to_int()
	modes := self.hir.funcs[callee].param_modes
	var has_hold = false

	for m in modes {
		if m == 2 {
			has_hold = true
			break
		}
	}

	var borrows_place = false

	for i in 0..argc {
		held := not has_hold or (i < modes.length().to_int_wrapping() and modes[i] == 2)

		if held and self.is_named_place(self.hir.extra[ex + 1 + i]) {
			borrows_place = true
			break
		}
	}

	if not borrows_place { return }

	shown := declared_name(self.hir.funcs[callee].name)
	record_error(
		self.hir,
		self.diags,
		operand,
		f"the result of `{shown}(..)` is a borrow of its arguments, so `?` cannot move its error out; write `{shown}(..).clone()?` to relay a copy, or take it from an owner",
	)
}

// The written form of a chain of string operations on a temporary, or empty when it
// starts at a name.
fn OwnChecker.chain_text(id UInt32) String {
	tag := self.hir.tag(id)
	if tag == HK_LOCAL_GET {
		return self.func.local_names[self.hir.lhs(id).to_int()].clone()
	}
	if tag == HK_STR_TRIM { return f"{self.chain_text(self.hir.lhs(id))}.trim(..)" }
	if tag == HK_STR_SLICE { return f"{self.chain_text(self.hir.lhs(id))}.slice(..)" }
	if tag == HK_STR_VIEW { return f"{self.chain_text(self.hir.lhs(id))}.view(..)" }

	return ""
}

// `trim` borrows its receiver; when that is built by `slice` and dropped at the end of
// the statement, a new owner would keep a view of freed text.
fn var OwnChecker.trim_of_temporary(id UInt32) Void {
	receiver := self.hir.lhs(id)
	if self.hir.tag(
		receiver
	) != HK_STR_SLICE and self.hir.tag(receiver) != HK_STR_VIEW {
		return
	}

	text := self.chain_text(id)
	if text.is_empty() { return }

	record_error(
		self.hir,
		self.diags,
		id,
		f"`{text}` borrows a temporary value that is gone when this statement ends; store `.clone()` of it",
	)
}

fn OwnChecker.call_short_text(id UInt32) String {
	tag := self.hir.tag(id)
	if tag == HK_LOCAL_GET {
		return self.func.local_names[self.hir.lhs(id).to_int()].clone()
	}

	if tag == HK_STRUCT_INIT {
		si := struct_idx(self.hir.ty(id))

		if si < self.hir.structs.length().to_int_wrapping() {
			sname := self.hir.structs[si].name
			sep := sname.last_index_of("__")
			var short = sname.clone()
			if sep != null {
				short = sname.slice(sep + 2, sname.length())
			}
			return f"{short}(..)"
		}
	}

	if tag == HK_CALL {
		callee := self.hir.lhs(id).to_int()

		if callee < self.hir.funcs.length().to_int_wrapping() {
			fname := self.hir.funcs[callee].name
			sep := fname.last_index_of("__")
			ex := self.hir.rhs(id).to_int()
			argc := self.hir.extra[ex].to_int()

			if sep != null and argc >= 1 {
				recv := self.call_short_text(self.hir.extra[ex + 1])
				mname := fname.slice(sep + 2, fname.length())
				if not recv.is_empty() { return f"{recv}.{mname}(..)" }
			}

			return f"{fname}(..)"
		}
	}

	return self.expr_text(id)
}

fn var OwnChecker.note_part_of_closing_temporary(
	call UInt32, callee Int, recv UInt32
) Void {
	if self.path_root(recv) >= 0 { return }

	owner_ty := self.hir.ty(recv)
	part_ty := self.hir.ty(call)
	if part_ty == owner_ty or not is_struct_ty(owner_ty) { return }

	osi := struct_idx(owner_ty)
	if osi >= self.resources.length().to_int_wrapping() or not self.resources[osi] {
		return
	}
	if not self.holds_resource(part_ty) { return }

	text := self.call_short_text(call)
	if text.is_empty() { return }

	record_error(
		self.hir,
		self.diags,
		call,
		f"`{text}` borrows a part of a temporary that closes when this statement ends; bind the owner first and borrow from it",
	)
}

// Whether `ty` is (or wraps in a nullable) a resource type with a `close` method.
fn OwnChecker.holds_resource_depth(ty UInt32, depth Int) Bool {
	if depth > 16 { return false }
	if is_nullable_ty(ty) {
		return self.holds_resource_depth(nullable_inner(ty), depth + 1)
	}
	if is_list_ty(ty) {
		return self.holds_resource_depth(self.hir.list_elems[list_idx(ty)], depth + 1)
	}

	if is_struct_ty(ty) {
		si := struct_idx(ty)
		if self.resources[si] { return true }

		st := self.hir.structs[si]
		if st.is_iface or st.is_word { return false }

		for fi in 0..st.field_types.length().to_int_wrapping() {
			if fi < st.field_borrows.length().to_int_wrapping() and st.field_borrows[fi] {
				continue
			}
			if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[fi] {
				continue
			}
			if self.holds_resource_depth(st.field_types[fi], depth + 1) {
				return true
			}
		}

		return false
	}

	return false
}

fn OwnChecker.holds_resource(ty UInt32) Bool {
	return self.holds_resource_depth(ty, 0)
}

// Source text of an expression node, falling back to `path_text`.
fn OwnChecker.expr_text(id UInt32) String {
	p := self.path_text(id)
	if not p.is_empty() { return p }

	sp := self.hir.span(id)
	file := sp.file.to_int()

	if file < self.sources.length().to_int_wrapping() {
		src := self.sources[file]
		s := sp.start.to_int()
		e := sp.end.to_int()
		if s >= 0 and e > s and e <= src.length().to_int_wrapping() {
			return src.slice(s.to_uint64_wrapping(), e.to_uint64_wrapping()).clone()
		}
	}

	return ""
}

// Builds a `local -> closure_node` map from `self.closure_of`.
fn OwnChecker.closure_map() Map[Int, UInt32] {
	var m = Map[Int, UInt32]()
	for i in 0..self.closure_of.length().to_int_wrapping() {
		if self.closure_of[i] != HIR_NONE { m[i] = self.closure_of[i] }
	}
	return m
}

// A promise closure is kept by the runtime and only reads what it captures.
fn var OwnChecker.check_promise_mutations(id UInt32) Void {
	if not is_promise_call(self.hir, id) { return }

	ex := self.hir.rhs(id).to_int()
	if self.hir.extra[ex].to_int() == 0 { return }

	var arg0 = self.hir.extra[ex + 1]
	var arg_blk = HIR_NONE

	while arg0 != HIR_NONE and self.hir.tag(arg0) == HK_BLOCK {
		arg_blk = arg0

		bex := self.hir.lhs(arg0).to_int()
		bcnt := self.hir.rhs(arg0).to_int()
		if bcnt == 0 { break }

		arg0 = self.hir.extra[bex + bcnt - 1]
	}

	if arg0 != HIR_NONE and self.hir.tag(arg0) == HK_LOCAL_GET {
		if arg_blk != HIR_NONE {
			init_n := self.block_local_init(arg_blk, self.hir.lhs(arg0))
			if init_n != HIR_NONE { arg0 = init_n }
		}

		if self.hir.tag(arg0) == HK_LOCAL_GET {
			lo := self.hir.lhs(arg0).to_int()
			if (
				lo >= 0 and lo < self.closure_of.length().to_int_wrapping()
				and self.closure_of[lo] != HIR_NONE
			) {
				arg0 = self.closure_of[lo]
			}
		}
	}

	if arg0 == HIR_NONE or self.hir.tag(arg0) != HK_CLOSURE { return }

	fid := self.hir.lhs(arg0)
	if not self.cf.changes.contains(fid) { return }

	caps := closure_captures(self.hir, arg0)
	var reported = Set[Int]()

	for ch in self.cf.changes[fid].clone() {
		var cap = HIR_NONE

		if ch.env_field == ENV_SELF {
			if not caps.is_empty() { cap = caps[0] }
		} else if ch.env_field.to_int() < caps.length().to_int_wrapping() {
			cap = caps[ch.env_field.to_int()]
		}

		lo := unwrap_local(self.hir, cap)
		if (
			lo < 0 or lo >= self.func.local_names.length().to_int_wrapping()
			or reported.contains(lo)
		) {
			continue
		}
		if self.holds_resource(self.func.local_types[lo]) { continue }

		reported.add(lo)

		name := self.func.local_names[lo]
		record_error(
			self.hir,
			self.diags,
			ch.node,
			f"this closure is kept by the runtime (a promise), so it only reads what it captures, but it changes `{name}`; clone the value inside the closure, or send changes through a pipe to one owner",
		)
	}
}

// A bound method borrows its receiver for the call: a callback closure passed to it
// cannot mutate that receiver.
fn var OwnChecker.check_bound_method_callback(id UInt32) Void {
	callee := self.hir.lhs(id)
	callee_lo := unwrap_local(self.hir, callee)
	if callee_lo < 0 or callee_lo >= self.closure_of.length().to_int_wrapping() {
		return
	}

	bm := self.closure_of[callee_lo]
	if not is_bound_method(self.hir, bm) { return }

	bm_caps := closure_captures(self.hir, bm)
	if bm_caps.is_empty() { return }

	recv_lo := unwrap_local(self.hir, bm_caps[0])
	if recv_lo < 0 or recv_lo >= self.root.length().to_int_wrapping() { return }

	recv_root := self.root[recv_lo]
	recv_name := self.func.local_names[recv_lo].clone()
	callee_name := self.func.local_names[callee_lo].clone()
	bm_sp := self.hir.span(bm)
	bm_txt := self.expr_text(bm)
	dot_idx := bm_txt.last_index_of(".")
	var at = where(self.hir, self.tables, bm)

	if dot_idx != null and bm_sp.file.to_int() < self.tables.length().to_int_wrapping() {
		off32 := (dot_idx + 1).to_uint32() or 0
		lc := self.tables[bm_sp.file.to_int()].line_col(bm_sp.start + off32)
		at = f"{lc.line}:{lc.column}"
	}

	ex := self.hir.rhs(id).to_int()
	ac := self.hir.extra[ex].to_int()

	for i in 0..ac {
		arg := self.hir.extra[ex + 1 + i]
		if self.hir.tag(arg) != HK_CLOSURE { continue }

		fid := self.hir.lhs(arg)
		if not self.cf.changes.contains(fid) { continue }

		caps := closure_captures(self.hir, arg)

		for ch in self.cf.changes[fid].clone() {
			var cap = HIR_NONE

			if ch.env_field == ENV_SELF {
				if not caps.is_empty() { cap = caps[0] }
			} else if ch.env_field.to_int() < caps.length().to_int_wrapping() {
				cap = caps[ch.env_field.to_int()]
			}

			lo := unwrap_local(self.hir, cap)
			if lo < 0 or lo >= self.root.length().to_int_wrapping() { continue }
			if self.root[lo] != recv_root { continue }

			msg := f"cannot change `{recv_name}` while `{callee_name}` borrows it (method value, at {at}); finish using `{callee_name}` before this, or build `{callee_name}` from a clone: bind `.clone()` of the captured value first and capture that binding"
			record_error(self.hir, self.diags, ch.node, msg.clone())
			record_error(self.hir, self.diags, arg, msg)
			break
		}
	}
}

// A mutating closure or bound method value holds the places it mutates for the duration
// of a call: passing it alongside (or calling it with) an overlapping operand is an
// error.
fn OwnChecker.collect_expr_writes(
	node UInt32, cmap &Map[Int, UInt32], var out &List[Int]
) Void {
	if node == HIR_NONE { return }

	tag := self.hir.tag(node)
	lhs := self.hir.lhs(node)
	rhs := self.hir.rhs(node)

	if tag == HK_LOCAL_ADDR {
		out.append(lhs.to_int())
		return
	}

	if tag == HK_LOCAL_SET or tag == HK_FIELD_SET {
		out.append(lhs.to_int())
		self.collect_expr_writes(rhs, cmap, out)
		return
	}

	if tag == HK_CLOSURE {
		var visited = Set[UInt32]()
		out.extend(closure_mutated_locals(
			self.hir, cmap, self.cf.mutates, self.cf.calls_env, node, visited
		))
		return
	}

	if tag == HK_CALL or tag == HK_INDIRECT_CALL {
		if tag == HK_INDIRECT_CALL {
			self.collect_expr_writes(lhs, cmap, out)

			lo := unwrap_local(self.hir, lhs)

			if lo >= 0 and cmap.contains(lo) {
				var visited = Set[UInt32]()
				out.extend(closure_mutated_locals(
					self.hir, cmap, self.cf.mutates, self.cf.calls_env, cmap[lo],
					visited
				))
			}
		}

		ex := rhs.to_int()
		ac := self.hir.extra[ex].to_int()
		for k in 0..ac {
			self.collect_expr_writes(self.hir.extra[ex + 1 + k], cmap, out)
		}
		return
	}

	if tag == HK_IF {
		self.collect_expr_writes(lhs, cmap, out)

		ex := rhs.to_int()
		self.collect_expr_writes(self.hir.extra[ex], cmap, out)
		self.collect_expr_writes(self.hir.extra[ex + 1], cmap, out)
		return
	}

	if tag == HK_MATCH {
		self.collect_expr_writes(lhs, cmap, out)

		ex := rhs.to_int()
		arm_count := self.hir.extra[ex].to_int()
		var at = ex + 1

		for _arm in 0..arm_count {
			bc := self.hir.extra[at + 2].to_int()
			body := self.hir.extra[at + 3 + bc * 2]
			self.collect_expr_writes(body, cmap, out)
			at += 4 + bc * 2
		}

		return
	}

	if tag == HK_BLOCK {
		ex := lhs.to_int()
		cnt := rhs.to_int()
		for k in 0..cnt {
			self.collect_expr_writes(self.hir.extra[ex + k], cmap, out)
		}
		return
	}

	if tag == HK_LOCAL_DEF or tag == HK_EXPR_STMT {
		self.collect_expr_writes(if tag == HK_LOCAL_DEF { rhs } else { lhs }, cmap, out)
		return
	}

	if (
		tag == HK_LIST_APPEND or tag == HK_LIST_EXTEND or tag == HK_LIST_CLEAR
		or tag == HK_LIST_POP
	) {
		self.collect_expr_writes(lhs, cmap, out)
		self.collect_expr_writes(rhs, cmap, out)
		return
	}
}

fn var OwnChecker.check_call_overlaps(id UInt32, is_indirect Bool) Void {
	ex := self.hir.rhs(id).to_int()
	ac := self.hir.extra[ex].to_int()
	var ops = List[UInt32]()
	if is_indirect { ops.append(self.hir.lhs(id)) }
	for i in 0..ac {
		ops.append(self.hir.extra[ex + 1 + i])
	}
	if ops.length() < 2 { return }

	var callee_name = ""
	var is_method = false

	if is_indirect {
		callee_name = self.expr_text(self.hir.lhs(id))
	} else {
		callee := self.hir.lhs(id).to_int()

		if callee < self.hir.funcs.length().to_int_wrapping() {
			cf := self.hir.funcs[callee]
			raw_fn := cf.name
			callee_name = declared_name(raw_fn)
			is_method = (
				(cf.param_names.length() > 0 and cf.param_names[0] == "self")
				or callee_name.contains("__")
			)

			if is_method {
				var base = raw_fn.clone()

				while true {
					last_sep := base.last_index_of("__")
					if last_sep == null { break }

					tail := base.slice(last_sep + 2, base.length())

					if (
						tail.starts_with("M")
						and tail.slice(1, tail.length()).parse_int() != null
					) {
						base = base.slice(0, last_sep).clone()
					} else {
						callee_name = tail.clone()
						break
					}
				}
			}
		}
	}

	diag := self.check_ops_overlaps(id, ops, callee_name, is_indirect, is_method)
	if diag != null {
		self.diags.append(diag)
	}
}

fn OwnChecker.check_ops_overlaps(
	id UInt32, ops &List[UInt32], callee_name &String, is_indirect, is_method Bool
) Diagnostic? {
	if ops.length() < 2 { return null }

	cmap := self.closure_map()
	var held_writes = List[List[Int]]()
	var passing_writes = List[List[Int]]()
	var reads = List[Int]()
	var all_reads = List[Int]()

	for op in ops {
		var hw = List[Int]()
		var pw = List[Int]()
		var cl = HIR_NONE

		if self.hir.tag(op) == HK_CLOSURE {
			cl = op
		} else {
			lo := unwrap_local(self.hir, op)
			if lo >= 0 and cmap.contains(lo) { cl = cmap[lo] }
		}

		if cl != HIR_NONE {
			var visited = Set[UInt32]()
			hw = closure_mutated_locals(
				self.hir, cmap, self.cf.mutates, self.cf.calls_env, cl, visited
			)
		} else if self.hir.tag(op) == HK_LOCAL_ADDR {
			hw.append(self.hir.lhs(op).to_int())
		} else {
			self.collect_expr_writes(op, cmap, pw)
		}

		held_writes.append(hw)
		passing_writes.append(pw)

		is_copy := self.copies(self.hir.ty(op))
		ar := if self.hir.tag(op) == HK_LOCAL_ADDR { -1 } else { self.path_root(op) }
		all_reads.append(
			if ar >= 0 and ar < self.root.length().to_int_wrapping() {
				self.root[ar]
			} else {
				-1
			}
		)

		r := if is_copy { -1 } else { ar }
		reads.append(
			if r >= 0 and r < self.root.length().to_int_wrapping() {
				self.root[r]
			} else {
				-1
			}
		)
	}

	for i in 0..ops.length().to_int_wrapping() {
		if held_writes[i].is_empty() and passing_writes[i].is_empty() { continue }

		for j in 0..ops.length().to_int_wrapping() {
			if i == j { continue }

			var overlap = false

			for w in held_writes[i] {
				wr := if w >= 0 and w < self.root.length().to_int_wrapping() {
					self.root[w]
				} else {
					w
				}

				if reads[j] == wr and wr >= 0 {
					overlap = true
					break
				}

				for wj in held_writes[j] {
					wjr := if wj >= 0 and wj < self.root.length().to_int_wrapping() {
						self.root[wj]
					} else {
						wj
					}

					if wr == wjr and wr >= 0 {
						overlap = true
						break
					}
				}

				if overlap { break }
			}

			if not overlap {
				for w in passing_writes[i] {
					wr := if w >= 0 and w < self.root.length().to_int_wrapping() {
						self.root[w]
					} else {
						w
					}

					// An argument that is a copy keeps the value it had when its
					// operand ran; the receiver of a method is read in place, copy or
					// not.
					snapshot := (
						self.copies(self.hir.ty(ops[j])) and not (is_method and j == 0)
					)

					if all_reads[j] == wr and wr >= 0 and not snapshot {
						overlap = true
						break
					}
				}
			}

			if not overlap { continue }

			raw_i := if (
				self.hir.tag(ops[i]) == HK_CALL
				and self.hir.lhs(
					ops[i]
				).to_int() < self.hir.funcs.length().to_int_wrapping()
			) {
				f"{declared_name(self.hir.funcs[self.hir.lhs(ops[i]).to_int()].name)}(..)"
			} else {
				self.expr_text(ops[i])
			}
			raw_j := if (
				self.hir.tag(ops[j]) == HK_CALL
				and self.hir.lhs(
					ops[j]
				).to_int() < self.hir.funcs.length().to_int_wrapping()
			) {
				f"{declared_name(self.hir.funcs[self.hir.lhs(ops[j]).to_int()].name)}(..)"
			} else {
				self.expr_text(ops[j])
			}
			i_is_cl := (
				self.hir.tag(ops[i]) == HK_CLOSURE
				and (
					raw_i.is_empty() or raw_i.starts_with("fn") or raw_i.contains("=>")
				)
			)
			j_is_cl := (
				self.hir.tag(ops[j]) == HK_CLOSURE
				and (
					raw_j.is_empty() or raw_j.starts_with("fn") or raw_j.contains("=>")
				)
			)
			i_disp := if i_is_cl {
				f"the closure at {where(self.hir, self.tables, ops[i])}"
			} else if raw_i.is_empty() or raw_i.contains("\n") {
				"argument `this value`"
			} else if is_indirect and i == 0 {
				f"the called value `{raw_i}`"
			} else if is_method and i == 0 {
				f"the receiver `{raw_i}`"
			} else {
				f"argument `{raw_i}`"
			}
			j_disp := if j_is_cl {
				f"the closure at {where(self.hir, self.tables, ops[j])}"
			} else if raw_j.is_empty() or raw_j.contains("\n") {
				"argument `this value`"
			} else if is_indirect and j == 0 {
				f"the called value `{raw_j}`"
			} else if is_method and j == 0 {
				f"the receiver `{raw_j}`"
			} else {
				f"argument `{raw_j}`"
			}
			return Diagnostic(
				phase: "ownership",
				span: self.hir.span(id).clone(),
				message: f"{i_disp} of `{callee_name}` is moved or changed in place but overlaps {j_disp}; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables or clone one first",
				code: "MS3000",
			)
		}
	}

	return null
}

// A closure reads what it captures; one that outlives the statement (passed to a
// `move` parameter, returned or stored) takes owned captures with it and cannot hold
// borrowed ones.
fn var OwnChecker.check_closure(id UInt32, escapes Bool) Void {
	env := self.hir.rhs(id)
	if env == HIR_NONE { return }

	if self.hir.tag(env) != HK_STRUCT_INIT {
		self.check_expr(env, false)
		return
	}

	ex := self.hir.rhs(env).to_int()
	argc := self.hir.extra[ex].to_int()

	for i in 0..argc {
		cap := self.hir.extra[ex + 1 + i]

		if self.hir.tag(cap) != HK_LOCAL_GET {
			self.check_expr(cap, false)
			continue
		}

		lo := self.hir.lhs(cap)
		taken := escapes and not self.copies(self.hir.ty(cap))

		if not taken {
			self.use_local(cap, lo, false)
			continue
		}

		if self.holds_look(self.hir.ty(cap)) { continue }

		self.use_local(id, lo, true)
	}
}

// Whether a value is built in the body rather than read out of something.
fn OwnChecker.made_here(value UInt32) Bool {
	tag := self.hir.tag(value)
	return (
		tag == HK_LIST_LIT or tag == HK_STRUCT_INIT or tag == HK_STR_LIT
		or tag == HK_STR_CONCAT
	)
}

// A `&` result has to be a part of a `hold` argument: a new value would be gone when
// the call ends.
fn var OwnChecker.ref_result(value UInt32) Void {
	if self.reported_result { return }

	var base = value
	var cloned_val = false

	while true {
		t := self.hir.tag(base)

		if (
			t == HK_FIELD_GET or t == HK_LIST_GET or t == HK_LIST_GET_OPT
			or t == HK_MAP_GET or t == HK_NULLABLE_UNWRAP or t == HK_NULLABLE_WRAP
		) {
			// A `&` field looks at something its record was handed: that is the part.
			if t == HK_FIELD_GET and self.looks_at(base) { return }

			base = self.hir.lhs(base)
			continue
		}

		if t == HK_CALL {
			callee := self.hir.lhs(base).to_int()

			if (
				callee < self.hir.funcs.length().to_int_wrapping()
				and (
					self.hir.funcs[callee].ret_borrow
					or self.holds_look(self.hir.funcs[callee].ret_type)
					or self.hir.funcs[callee].param_modes.any(m => m == 2)
				)
			) {
				ex := self.hir.rhs(base).to_int()
				argc := self.hir.extra[ex].to_int()
				modes := self.hir.funcs[callee].param_modes
				var held_arg = HIR_NONE

				for i in 0..argc {
					if i < modes.length().to_int_wrapping() and modes[i] == 2 {
						held_arg = self.hir.extra[ex + 1 + i]
						break
					}
				}

				if held_arg == HIR_NONE and argc > 0 {
					held_arg = self.hir.extra[ex + 1]
				}

				if held_arg != HIR_NONE {
					base = held_arg
					continue
				}
			}
		}

		break
	}

	tag := self.hir.tag(base)
	if (
		self.cloned[base.to_int()] or tag == HK_VALUE_CLONE or tag == HK_STR_CLONE
		or tag == HK_LIST_CLONE or tag == HK_MAP_CLONE
	) {
		cloned_val = true
	}

	var bad = cloned_val

	if not bad and tag == HK_LOCAL_GET {
		local := self.hir.lhs(base).to_int()

		if (
			local < self.list_has_held.length().to_int_wrapping()
			and self.list_has_held[local] and self.list_has_owned[local]
		) {
			self.reported_result = true
			self.diags.append(Diagnostic(
				phase: "ownership",
				span: self.func.span.clone(),
				message: "a `&` result must be a part of a `hold` argument, but this body also puts a value it owns into the result; clone the part of the argument or keep only parts of the held argument",
				code: "MS3000",
			))
			return
		}

		if (
			local < self.list_has_owned.length().to_int_wrapping()
			and self.list_has_owned[local] and not self.list_has_held[local]
		) {
			bad = true
		} else {
			var root = if local < self.root.length().to_int_wrapping() {
				self.root[local]
			} else {
				local
			}
			if (
				root < self.item_src.length().to_int_wrapping()
				and self.item_src[root] >= 0
			) {
				root = self.item_src[root]
			}

			held := (
				root < self.func.param_modes.length().to_int_wrapping()
				and root < self.func.param_names.length().to_int_wrapping()
				and (
					self.func.param_modes[root] == 2
					or (
						root < self.func.param_is_var.length().to_int_wrapping()
						and self.func.param_is_var[root]
					)
				)
			)

			// Only a local the body made itself is certainly a new value: others may be
			// parts of a held argument (a matched payload, a destructured name).
			made := (
				root < self.def_at.length().to_int_wrapping()
				and self.def_at[root] != HIR_NONE
				and self.made_here(self.hir.rhs(self.def_at[root]))
			)
			non_held_param := (
				root < self.func.param_names.length().to_int_wrapping() and not held
				and not self.copies(self.func.param_types[root])
			)

			if non_held_param {
				self.reported_result = true
				self.diags.append(Diagnostic(
					phase: "ownership",
					span: self.func.span.clone(),
					message: f"the result is a part of `{self.func.param_names[root]}`, so the signature must say `hold` for it; write `hold` before it, or return a `.clone()`",
					code: "MS3000",
				))
				return
			}

			bad = made and not held
		}
	} else if (
		not bad
		and tag == HK_MAP_KEYS
		and (
			is_map_ty(self.hir.ty(self.hir.lhs(base)))
			or is_set_ty(self.hir.ty(self.hir.lhs(base)))
		)
	) {
		bad = not self.copies(self.hir.ty(base))
	} else if not bad and tag == HK_CALL {
		callee := self.hir.lhs(base).to_int()

		// A string runtime call (`trim_end` and the like) may answer a part of its
		// operand; other non-borrowing extern calls (e.g. `Set.values()`) build a
		// fresh temporary value.
		bad = (
			callee < self.hir.funcs.length().to_int_wrapping()
			and not self.hir.funcs[callee].ret_borrow
			and not (
				self.hir.funcs[callee].is_extern and self.hir.ty(base) == TY_STRING
			)
			and not self.copies(self.hir.ty(base))
		)
	} else if (
		not bad and self.made_here(base) and not self.copies(self.hir.ty(base))
		and not self.holds_look(self.hir.ty(base))
	) {
		bad = true
	} else if not bad {
		return
	}

	if not bad { return }

	var ref_sp = self.func.span.clone()

	if (
		(not self.func.param_names.is_empty() and self.func.param_names[0] == "self")
		or declared_name(self.func.name).contains("__")
	) {
		fidx := ref_sp.file.to_int()

		if fidx < self.sources.length().to_int_wrapping() {
			src := self.sources[fidx]
			var p = ref_sp.start.to_int()
			lim := if ref_sp.end.to_int() < src.length().to_int_wrapping() {
				ref_sp.end.to_int()
			} else {
				src.length().to_int_wrapping()
			}
			while (p < lim and src.view_bytes()[p] != 46 and src.view_bytes()[p] != 40) {
				p += 1
			}

			if p < lim and src.view_bytes()[p] == 46 {
				ms_start := (p + 1).to_uint32() or ref_sp.start
				ref_sp = Span(ref_sp.file, ms_start, ref_sp.end)
			}
		}
	}

	self.reported_result = true
	self.diags.append(Diagnostic(
		phase: "ownership",
		span: ref_sp,
		message: "a `&` result must be a part of a `hold` argument, but this body returns a new value; remove the `&` or return a part of the held argument",
		code: "MS3000",
	))
}

// The initializer of `local` inside `block`, or HIR_NONE.
fn OwnChecker.block_local_init(block, local UInt32) UInt32 {
	if block == HIR_NONE or self.hir.tag(block) != HK_BLOCK { return HIR_NONE }

	ex := self.hir.lhs(block).to_int()
	count := self.hir.rhs(block).to_int()

	for i in 0..count {
		st := self.hir.extra[ex + i]
		if self.hir.tag(st) == HK_LOCAL_DEF and self.hir.lhs(st) == local {
			return self.hir.rhs(st)
		}
	}

	return HIR_NONE
}

// If `node` is a synthetic block whose first statement binds a compiler temporary
// with `prefix`, returns its initializer; else HIR_NONE.
fn OwnChecker.block_first_temp_init(node UInt32, prefix &String) UInt32 {
	if node == HIR_NONE or self.hir.tag(node) != HK_BLOCK { return HIR_NONE }
	if self.hir.rhs(node) == 0 { return HIR_NONE }

	first := self.hir.extra[self.hir.lhs(node).to_int()]
	if self.hir.tag(first) != HK_LOCAL_DEF { return HIR_NONE }

	lid := self.hir.lhs(first).to_int()
	if (
		lid >= self.func.local_names.length().to_int_wrapping()
		or not self.func.local_names[lid].starts_with(prefix)
	) {
		return HIR_NONE
	}

	return self.hir.rhs(first)
}

// Returns the native view operation name if `node` is a borrowing view operation,
// else empty.
fn OwnChecker.native_view_op(node UInt32) String {
	if node == HIR_NONE or self.cloned[node.to_int()] { return "" }

	tag := self.hir.tag(node)
	if tag == HK_STR_TRIM { return "trim" }
	if tag == HK_STR_VIEW or tag == HK_BYTES_VIEW { return "view" }
	if tag == HK_STR_SPLIT { return "split" }
	if tag == HK_STR_LINES { return "lines" }
	if tag == HK_MAP_KEYS and is_map_ty(self.hir.ty(self.hir.lhs(node))) {
		return "keys"
	}
	if tag == HK_MAP_VALUES { return "values" }

	if tag == HK_BLOCK {
		sl := self.block_first_temp_init(node, "__lsl_s_")
		if sl != HIR_NONE and is_list_ty(self.hir.ty(sl)) { return "slice" }
	}

	if tag == HK_CALL {
		callee := self.hir.lhs(node).to_int()

		if callee < self.hir.funcs.length().to_int_wrapping() {
			name := declared_name(self.hir.funcs[callee].name)
			ex := self.hir.rhs(node).to_int()
			argc := self.hir.extra[ex].to_int()
			if name == "msrt_string_chars" and argc > 0 { return "chars" }
			if name == "msrt_string_lines" and argc > 0 { return "lines" }

			if name == "slice" and argc > 0 {
				recv := self.hir.extra[ex + 1]
				if (self.hir.funcs[callee].ret_borrow or is_list_ty(self.hir.ty(recv))) {
					return "slice"
				}
			}

			if name == "chars" and argc > 0 {
				recv := self.hir.extra[ex + 1]
				if (self.hir.funcs[callee].ret_borrow or self.hir.ty(recv) == TY_STRING) {
					return "chars"
				}
			}
		}
	}

	return ""
}

fn is_lent_collection_op(op &String) Bool => (
	op == "slice" or op == "keys" or op == "values" or op == "split" or op == "lines"
	or op == "chars"
)

// The receiver expression borrowed by a native view operation.
fn OwnChecker.native_view_src(node UInt32) UInt32 {
	tag := self.hir.tag(node)

	if tag == HK_BLOCK {
		sl := self.block_first_temp_init(node, "__lsl_s_")
		if sl != HIR_NONE and is_list_ty(self.hir.ty(sl)) { return sl }

		return HIR_NONE
	}

	if tag == HK_CALL {
		ex := self.hir.rhs(node).to_int()
		if self.hir.extra[ex].to_int() > 0 { return self.hir.extra[ex + 1] }

		return HIR_NONE
	}

	return self.hir.lhs(node)
}

// Unwraps `or`, `?`, `get_or`, `or_else`, `get`, and nullable unwrap around a view
// expression, returning HIR_NONE if any layer is explicitly cloned.
fn OwnChecker.unwrap_view_expr(node UInt32) UInt32 {
	var cur = node

	while cur != HIR_NONE {
		if self.cloned[cur.to_int()] { return HIR_NONE }
		if not self.native_view_op(cur).is_empty() { return cur }

		tag := self.hir.tag(cur)
		if tag == HK_LIST_GET_OPT { return cur }

		if tag == HK_CALL {
			callee := self.hir.lhs(cur).to_int()

			if callee < self.hir.funcs.length().to_int_wrapping() {
				if self.hir.funcs[callee].ret_borrow { return cur }

				cname := declared_name(self.hir.funcs[callee].name)

				if cname == "get_or" or cname == "or_else" or cname == "get" {
					ex := self.hir.rhs(cur).to_int()

					if self.hir.extra[ex].to_int() > 0 {
						cur = self.hir.extra[ex + 1]
						continue
					}
				}
			}
		}

		if tag == HK_NULLABLE_OR {
			if self.hir.ty(self.hir.rhs(cur)) == TY_NEVER { break }

			cur = self.hir.lhs(cur)
			continue
		}

		if (
			tag == HK_TRY or tag == HK_NULLABLE_UNWRAP or tag == HK_NULLABLE_WRAP
			or tag == HK_RES_UNWRAP_OK or tag == HK_EXPR_STMT
		) {
			cur = self.hir.lhs(cur)
			continue
		}

		if tag == HK_BLOCK {
			var inner = self.block_first_temp_init(cur, "__rg_r_")
			if inner == HIR_NONE {
				inner = self.block_first_temp_init(cur, "__roe_")
			}
			if inner == HIR_NONE {
				inner = self.block_first_temp_init(cur, "__rge_")
			}
			if inner == HIR_NONE {
				inner = self.block_first_temp_init(cur, "__ro_")
			}
			if inner == HIR_NONE {
				inner = self.block_first_temp_init(cur, "__rgo_r_")
			}

			if inner != HIR_NONE {
				cur = inner
				continue
			}
		}

		break
	}

	return HIR_NONE
}

fn callee_short_name(cf &HirFunc) String {
	raw_fn := cf.name
	var shown = declared_name(raw_fn)
	is_method := (
		(cf.param_names.length() > 0 and cf.param_names[0] == "self")
		or shown.contains("__")
	)

	if is_method {
		var base = raw_fn.clone()

		while true {
			last_sep := base.last_index_of("__")
			if last_sep == null { break }

			tail := base.slice(last_sep + 2, base.length())

			if (
				tail.starts_with("M")
				and tail.slice(1, tail.length()).parse_int() != null
			) {
				base = base.slice(0, last_sep).clone()
			} else {
				shown = tail.clone()
				break
			}
		}
	}

	return shown
}

// Checks whether `rhs` (possibly unwrapped through `get_or`, `or_else`, `get`, `?`,
// or `or`) is a native view or `&`-returning call being kept in an owning position.
fn var OwnChecker.check_view_kept(rhs UInt32, include_ret_borrow Bool = true) Bool {
	if rhs == HIR_NONE or self.cloned[rhs.to_int()] { return false }

	cur := self.unwrap_view_expr(rhs)
	if cur == HIR_NONE { return false }

	op := self.native_view_op(cur)

	if op.is_empty() {
		if (
			include_ret_borrow and self.hir.tag(cur) == HK_LIST_GET_OPT
			and not self.cloned[cur.to_int()] and not self.copies(self.hir.ty(cur))
		) {
			recv := self.hir.lhs(cur)

			if self.path_root(recv) >= 0 {
				idx_node := self.hir.rhs(cur)
				shown := if (
					self.hir.tag(idx_node) == HK_INT_LIT
					and self.hir.lhs(
						idx_node
					).to_int() < self.hir.ints.length().to_int_wrapping()
					and self.hir.ints[
						self.hir.lhs(idx_node).to_int()
					] == 0
				) {
					"first"
				} else if self.hir.tag(idx_node) == HK_SUB_CHECKED {
					"last"
				} else {
					"get"
				}
				record_error(
					self.hir,
					self.diags,
					cur,
					f"`{shown}` returns a reference into `{self.path_text(recv)}`, which this position would keep; store `.clone()` of it, or use it in place",
				)
				self.reported_held.add(rhs)
				self.reported_held.add(cur)
				return true
			}
		}

		if (
			include_ret_borrow and self.hir.tag(cur) == HK_CALL
			and not self.cloned[cur.to_int()]
		) {
			callee := self.hir.lhs(cur).to_int()

			if (
				callee < self.hir.funcs.length().to_int_wrapping()
				and self.hir.funcs[callee].ret_borrow
			) {
				cf := self.hir.funcs[callee]
				ex := self.hir.rhs(cur).to_int()

				for i in 0..self.hir.extra[ex].to_int() {
					arg := self.hir.extra[ex + 1 + i]
					if self.path_root(arg) < 0 or self.copies(self.hir.ty(arg)) {
						continue
					}

					shown := callee_short_name(cf)
					record_error(
						self.hir,
						self.diags,
						cur,
						f"`{shown}` returns a reference into `{self.path_text(arg)}`, which this position would keep; store `.clone()` of it, or use it in place",
					)
					self.reported_held.add(rhs)
					self.reported_held.add(cur)
					return true
				}
			}
		}

		return false
	}

	src := self.native_view_src(cur)

	if (
		self.hir.tag(cur) == HK_STR_TRIM
		and (self.hir.tag(src) == HK_STR_SLICE or self.hir.tag(src) == HK_STR_VIEW)
	) {
		self.trim_of_temporary(cur)
		return true
	}

	if self.path_root(src) >= 0 {
		src_text := self.expr_text(src)

		if not src_text.is_empty() {
			record_error(
				self.hir,
				self.diags,
				rhs,
				f"`{op}` borrows `{src_text}`, which this position would keep; store `.clone()` of it, or use it in place",
			)
			self.reported_held.add(rhs)
			self.reported_held.add(cur)
			return true
		}
	}

	return false
}

// A result handed out as an owned value that is really a part of an argument: the
// signature has to say so.
fn var OwnChecker.result_part(value UInt32) Void {
	if self.reported_result { return }

	// Native views (`text.view(...)`, `bytes.view(...)`, `text.trim()`) borrow their
	// receiver even when the type is `Bytes`.
	var vbase = value
	if self.hir.tag(vbase) == HK_NULLABLE_WRAP { vbase = self.hir.lhs(vbase) }

	vtag := self.hir.tag(vbase)

	if (
		not self.cloned[vbase.to_int()]
		and (vtag == HK_STR_VIEW or vtag == HK_BYTES_VIEW or vtag == HK_STR_TRIM)
	) {
		recv := self.hir.lhs(vbase)

		if (
			vtag == HK_STR_TRIM
			and (
				self.hir.tag(recv) == HK_STR_SLICE or self.hir.tag(recv) == HK_STR_VIEW
			)
		) {
			text := self.chain_text(vbase)

			if not text.is_empty() {
				self.reported_result = true
				record_error(
					self.hir,
					self.diags,
					vbase,
					f"`{text}` borrows a temporary value that is gone when this function returns; return `.clone()` of it",
				)
				return
			}
		}

		if vtag == HK_STR_VIEW or vtag == HK_BYTES_VIEW {
			rroot := self.path_root(recv)

			if rroot >= 0 and rroot < self.func.local_names.length().to_int_wrapping() {
				name := self.func.local_names[rroot]
				kind := if self.hir.ty(vbase) == TY_BYTES { "Bytes" } else { "String" }
				self.reported_result = true
				record_error(
					self.hir,
					self.diags,
					vbase,
					f"cannot return a view of `{name}`: a returned `{kind}` is owned and a view only borrows `{name}`; copy it with `.clone()` after the view",
				)
				return
			}
		}
	}

	if self.copies(self.hir.ty(value)) { return }
	if self.is_iface(self.hir.ty(value)) { return }

	var base = value
	if self.hir.tag(base) == HK_NULLABLE_WRAP { base = self.hir.lhs(base) }
	if self.cloned[base.to_int()] { return }

	top := self.hir.tag(base)
	var parts = 0
	var block = HIR_NONE

	while true {
		t := self.hir.tag(base)

		if (
			t == HK_FIELD_GET or t == HK_LIST_GET or t == HK_MAP_GET or t == HK_STR_TRIM
			or t == HK_NULLABLE_UNWRAP
		) {
			base = self.hir.lhs(base)
			parts += 1
			continue
		}

		if t == HK_EXPR_STMT {
			base = self.hir.lhs(base)
			continue
		}

		if t == HK_BLOCK {
			count := self.hir.rhs(base).to_int()
			if count == 0 { break }

			block = base
			base = self.hir.extra[self.hir.lhs(base).to_int() + count - 1]
			continue
		}

		if t == HK_LOCAL_GET and block != HIR_NONE {
			init := self.block_local_init(block, self.hir.lhs(base))

			if init != HIR_NONE {
				base = init
				block = HIR_NONE
				continue
			}
		}

		break
	}

	if self.hir.tag(base) != HK_LOCAL_GET {
		if self.owned_return_node == HIR_NONE and self.made_here(value) {
			self.owned_return_node = value
		}
		return
	}

	local := self.hir.lhs(base).to_int()
	if local >= self.root.length().to_int_wrapping() { return }

	var root = self.root[local]

	while root < self.item_src.length().to_int_wrapping() and self.item_src[root] >= 0 {
		root = self.item_src[root]
		parts += 1
	}

	if top == HK_STR_TRIM and root >= self.func.param_names.length().to_int_wrapping() {
		name := self.func.local_names[root]
		self.reported_result = true
		record_error(
			self.hir,
			self.diags,
			value,
			f"cannot return a view of `{name}`: a returned `String` is owned and a view only borrows `{name}`; copy it with `.clone()` after the view",
		)
		return
	}

	if (
		root >= self.func.param_names.length().to_int_wrapping()
		or root >= self.func.param_modes.length().to_int_wrapping()
	) {
		if self.owned_return_node == HIR_NONE {
			self.owned_return_node = value
		}
		return
	}

	mode := self.func.param_modes[root]

	if mode == 2 {
		self.reported_result = true
		if self.borrowed_return_node == HIR_NONE {
			self.borrowed_return_node = value
		}
		self.borrowed_return_is_hold = true
		return
	}

	if mode == 0 and parts > 0 and self.borrowed_return_node == HIR_NONE {
		self.borrowed_return_node = value
	}

	// Plain field and element paths are reported where they are handed on.
	if mode != 0 or parts == 0 or top == HK_FIELD_GET or top == HK_LIST_GET { return }
	if (
		(
			root < self.func.param_is_var.length().to_int_wrapping()
			and self.func.param_is_var[root]
		)
		or is_fn_ty(self.func.param_types[root])
	) {
		return
	}

	self.reported_result = true
	self.diags.append(Diagnostic(
		phase: "ownership",
		span: self.func.span.clone(),
		message: f"the result is a part of `{self.func.param_names[root]}`, so the signature must say `hold` for it; write `hold` before it, or return a `.clone()`",
		code: "MS3000",
	))
}

// Whether a type holds a record with a `&` field (directly, in a list, nullable, or
// nested record).
fn OwnChecker.holds_look_depth(ty UInt32, depth Int) Bool {
	if depth > 8 { return false }
	if is_list_ty(ty) {
		return self.holds_look_depth(self.hir.list_elems[list_idx(ty)], depth + 1)
	}
	if is_nullable_ty(ty) {
		return self.holds_look_depth(nullable_inner(ty), depth + 1)
	}
	if not is_struct_ty(ty) { return false }

	st := self.hir.structs[struct_idx(ty)]
	for look in st.field_borrows {
		if look { return true }
	}
	for ft in st.field_types {
		if ft != ty and self.holds_look_depth(ft, depth + 1) { return true }
	}
	return false
}

// Whether a record type has a field written `&`.
fn OwnChecker.holds_look(ty UInt32) Bool => self.holds_look_depth(ty, 0)

// Whether the current function returns a `&` result (explicitly, or via a record/list
// carrying a `&` field).
fn OwnChecker.is_ref_result() Bool => (
	self.func.ret_borrow or self.holds_look(self.func.ret_type)
)

// Whether the current function has any parameter that can back a `&` result.
fn OwnChecker.has_held_param() Bool {
	for i in 0..self.func.param_types.length().to_int_wrapping() {
		if (
			i < self.func.param_modes.length().to_int_wrapping()
			and self.func.param_modes[i] == 2
		) {
			return true
		}
		if (
			i < self.func.param_is_var.length().to_int_wrapping()
			and self.func.param_is_var[i]
		) {
			return true
		}
		if self.holds_look(self.func.param_types[i]) {
			return true
		}
		if (
			i == 0 and i < self.func.param_modes.length().to_int_wrapping()
			and self.func.param_modes[0] == 1 and not self.func.ret_borrow
			and self.holds_look(self.func.ret_type)
		) {
			return true
		}
	}

	return false
}

// A `var` is a value of its own: it cannot start as a part of something the caller
// keeps, nor as a `&` result that points into an argument. Returns whether it
// reported.
fn var OwnChecker.var_takes(lid, rhs UInt32, is_def Bool = false) Bool {
	if (
		not self.func.local_mut[lid.to_int()] or self.synthetic(lid.to_int())
		or self.copies(self.func.local_types[lid.to_int()])
	) {
		return false
	}
	if self.check_view_kept(rhs, false) { return true }

	check_rhs := if self.hir.tag(rhs) == HK_NULLABLE_OR {
		self.hir.lhs(rhs)
	} else {
		rhs
	}
	tag := self.hir.tag(check_rhs)

	if tag == HK_LOCAL_GET and not self.cloned[check_rhs.to_int()] {
		src := self.hir.lhs(check_rhs).to_int()

		if src >= 0 and src < self.root.length().to_int_wrapping() {
			vname := self.func.local_names[lid.to_int()]
			sname := self.func.local_names[src]
			no_clone := (
				self.is_iface(self.hir.ty(check_rhs))
				or self.holds_resource(self.hir.ty(check_rhs))
			)

			if (
				src < self.func.param_names.length().to_int_wrapping()
				and not (
					src < self.func.param_is_var.length().to_int_wrapping()
					and self.func.param_is_var[src]
				)
				and not (
					src < self.func.param_modes.length().to_int_wrapping()
					and self.func.param_modes[src] == 1
				)
				and not is_fn_ty(self.func.param_types[src])
			) {
				if no_clone {
					record_error(
						self.hir,
						self.move_diags,
						check_rhs,
						f"`var {vname}` cannot take `{sname}`: the caller keeps it, and a `var` is a value of its own; it has no `.clone()`, so use `{sname}` in place, or take it with a `move` parameter",
					)
				} else {
					record_error(
						self.hir,
						self.move_diags,
						check_rhs,
						f"`var {vname}` cannot take `{sname}`: the caller keeps it, and a `var` is a value of its own; copy it with `{sname}.clone()`, or change it in place through `{sname}`",
					)
				}

				return true
			}

			if (
				self.views[src]
				or (self.root[src] != src and not self.synthetic(self.root[src]))
			) {
				if no_clone {
					record_error(
						self.hir,
						self.move_diags,
						check_rhs,
						f"`var {vname}` cannot take `{sname}`: it is borrowed, and a `var` is a value of its own; it has no `.clone()`, so use `{sname}` in place",
					)
				} else {
					record_error(
						self.hir,
						self.move_diags,
						check_rhs,
						f"`var {vname}` cannot take `{sname}`: it is borrowed, and a `var` is a value of its own; copy it with `{sname}.clone()`",
					)
				}

				return true
			}
		}

		return false
	}

	if tag == HK_LIST_GET_OPT and not self.cloned[check_rhs.to_int()] {
		if check_rhs == rhs {
			if is_def {
				self.view_vars.add(lid)
				return false
			}

			if self.view_vars.contains(lid) { return false }
		}

		recv := self.hir.lhs(check_rhs)

		if self.path_root(recv) >= 0 and not self.copies(self.hir.ty(recv)) {
			record_error(
				self.hir,
				self.diags,
				check_rhs,
				f"`first` returns a reference into `{self.path_text(recv)}`, which this position would keep; store `.clone()` of it, or use it in place",
			)
			return true
		}

		return false
	}

	if tag == HK_CALL and not self.cloned[check_rhs.to_int()] {
		callee := self.hir.lhs(check_rhs).to_int()
		if (
			callee >= self.hir.funcs.length().to_int_wrapping()
			or not self.hir.funcs[callee].ret_borrow
		) {
			return false
		}

		// A `var` initialized directly from a `&`-returning call holds a view and may
		// be reassigned to another `&`-returning call; unwrapping it (`or`) or
		// assigning a
		// `&` call into an owning `var` still requires `.clone()`.
		if check_rhs == rhs {
			if is_def {
				self.view_vars.add(lid)
				return false
			}

			if self.view_vars.contains(lid) { return false }
		}

		ex := self.hir.rhs(check_rhs).to_int()

		for i in 0..self.hir.extra[ex].to_int() {
			arg := self.hir.extra[ex + 1 + i]
			if self.path_root(arg) < 0 or self.copies(self.hir.ty(arg)) { continue }

			shown := declared_name(self.hir.funcs[callee].name)
			record_error(
				self.hir,
				self.diags,
				check_rhs,
				f"`{shown}` returns a reference into `{self.path_text(arg)}`, which this position would keep; store `.clone()` of it, or use it in place",
			)
			return true
		}

		return false
	}

	if tag != HK_FIELD_GET and tag != HK_LIST_GET { return false }
	if self.cloned[rhs.to_int()] { return false }
	if self.closure_at != HIR_NONE and self.takes_from_env(rhs) { return false }

	root := self.path_root(rhs)
	path := self.path_text(rhs)
	if root < 0 or path.is_empty() { return false }

	if (
		root >= self.func.param_names.length().to_int_wrapping()
		and self.func.local_mut[root] and self.holds_resource(self.hir.ty(rhs))
	) {
		record_error(
			self.hir,
			self.move_diags,
			rhs,
			f"`var {self.func.local_names[lid.to_int()]}` cannot take the resource `{path}`: it would leave `{self.func.local_names[root]}` with a hole; use it in place, or take it with `part := {path}` and refill `{path} = ...` in the next statement",
		)
		return true
	}

	if tag != HK_FIELD_GET or root >= self.func.param_names.length().to_int_wrapping() {
		return false
	}
	if (
		root < self.func.param_modes.length().to_int_wrapping()
		and self.func.param_modes[root] == 1
	) {
		return false
	}

	record_error(
		self.hir,
		self.move_diags,
		rhs,
		f"`var {self.func.local_names[lid.to_int()]}` cannot take `{path}`: the caller keeps it, and a `var` is a value of its own; copy it with `{path}.clone()`, or change it in place through `{self.func.local_names[root]}`",
	)
	return true
}

fn var OwnChecker.check_expr(id UInt32, move_target Bool) Void {
	if id == HIR_NONE { return }

	self.clock += 1

	tag := self.hir.tag(id)

	// A slot the compiler shifts on purpose (`insert`, `prepend`) is moved out of the
	// list and refilled by the same statement.
	if (
		(tag == HK_FIELD_GET or tag == HK_LIST_GET) and move_target
		and not self.hir.raw_list_gets.contains(id)
	) {
		self.field_handed_on(id)
	}

	if tag == HK_FIELD_GET {
		// A field handed on is a use of that path only; reading one is a use of the
		// record.
		path := self.path_text(id)
		named := not path.is_empty()

		if named {
			key := f"{self.path_root(id)}:{path}"
			var uses = (self.field_uses.get(key) or List[Int]()).clone()
			uses.append(self.clock)
			self.field_uses[key.clone()] = uses
			self.field_seen[key] = self.clock
		}

		was := self.in_field

		// A scalar field of the record itself is no part of what moving another field
		// takes.
		scalar := (
			self.copies(self.hir.ty(id))
			and self.hir.tag(self.hir.lhs(id)) == HK_LOCAL_GET
		)
		self.in_field = (
			named and (scalar or (move_target and not self.copies(self.hir.ty(id))))
		)
		self.check_expr(self.hir.lhs(id), false)
		self.in_field = was
		return
	}

	if tag == HK_LOCAL_ADDR {
		// A place handed to an operation that reads or changes it in place.
		self.use_local(id, self.hir.lhs(id), false)
		return
	}

	if tag == HK_LOCAL_GET {
		self.use_local(
			id, self.hir.lhs(id), move_target and not self.cloned[id.to_int()]
		)
		return
	}

	if tag == HK_NULLABLE_OR {
		// `x or d` handed to a new owner takes the payload of `x`; a scalar payload is copied.
		self.check_expr(
			self.hir.lhs(id), move_target and not self.copies(self.hir.ty(id))
		)
		self.check_expr(self.hir.rhs(id), false)
		return
	}

	if tag == HK_STRUCT_INIT {
		// Each field takes its argument, except a `&` field, which looks at it.
		ex := self.hir.rhs(id).to_int()
		looks := self.hir.structs[self.hir.lhs(id).to_int()].field_borrows.clone()

		for i in 0..self.hir.extra[ex].to_int() {
			takes := i >= looks.length().to_int_wrapping() or not looks[i]
			arg := self.hir.extra[ex + 1 + i]
			if takes { void self.check_view_kept(arg) }
			self.check_expr(arg, takes)
		}

		return
	}

	if tag == HK_NEG_CHECKED or tag == HK_NOT or tag == HK_PRINT {
		self.check_expr(self.hir.lhs(id), false)
		return
	}

	if is_binary_check_tag(tag) {
		var spine = List[UInt32]()
		var cur = id

		while cur != HIR_NONE and is_binary_check_tag(self.hir.tag(cur)) {
			spine.append(cur)
			cur = self.hir.lhs(cur)
		}

		if cur != HIR_NONE { self.check_expr(cur, false) }

		var si = spine.length().to_int_wrapping() - 1

		while si >= 0 {
			self.check_expr(self.hir.rhs(spine[si]), false)
			si -= 1
		}

		return
	}

	if tag == HK_VALUE_CLONE {
		recv := self.hir.lhs(id)
		if self.holds_look(self.hir.ty(recv)) {
			record_error(
				self.hir,
				self.diags,
				id,
				"a value with a `&` field looks at another value, so it has no copy of its own; clone the part you need, such as its items",
			)
		}
		self.check_expr(recv, false)
		return
	}

	if (
		tag == HK_STR_LEN or tag == HK_STR_IS_EMPTY or tag == HK_STR_CLONE
		or tag == HK_STR_VIEW_BYTES or tag == HK_INT_TO_STR or tag == HK_IFACE_TO_STRING
		or tag == HK_LIST_LEN or tag == HK_LIST_CLONE or tag == HK_CAST
		or tag == HK_IS_NOT_NULL or tag == HK_NULLABLE_UNWRAP or tag == HK_FIELD_GET
		or tag == HK_ENUM_TAG or tag == HK_ENUM_FIELD or tag == HK_MAP_LEN
		or tag == HK_MAP_CLONE or tag == HK_MAP_KEYS or tag == HK_MAP_VALUES
		or tag == HK_STR_TRIM or tag == HK_STR_LOWER or tag == HK_STR_LINES
		or tag == HK_STR_SCALAR_LEN or tag == HK_FLOAT_TO_STR or tag == HK_STR_SLICE
		or tag == HK_STR_VIEW
	) {
		// Reads its operand.
		self.check_expr(self.hir.lhs(id), false)
		return
	}

	if (
		tag == HK_STR_CONCAT or tag == HK_STR_EQ or tag == HK_STR_CONTAINS
		or tag == HK_STR_STARTS_WITH or tag == HK_STR_ENDS_WITH
		or tag == HK_STR_SCALAR_TEXT or tag == HK_LIST_GET or tag == HK_LIST_JOIN
		or tag == HK_MAP_GET or tag == HK_MAP_CONTAINS or tag == HK_STR_SPLIT
		or tag == HK_STR_REPEAT or tag == HK_STR_LAST_INDEX_OF or tag == HK_STR_INDEX_OF
		or tag == HK_LIST_GET_OPT or tag == HK_LIST_REPEAT
	) {
		// Reads both operands.
		self.check_expr(self.hir.lhs(id), false)
		self.check_expr(self.hir.rhs(id), false)
		return
	}

	if tag == HK_LIST_MAP {
		// `list.map(x => body)`: each result is a new value.
		ex := self.hir.rhs(id).to_int()
		self.check_expr(self.hir.extra[ex], false)
		self.closure_result(self.hir.extra[ex + 1], id, self.hir.lhs(id))
		return
	}

	if tag == HK_NULLABLE_WRAP {
		self.check_expr(self.hir.lhs(id), move_target)
		return
	}

	if tag == HK_RES_OK or tag == HK_RES_ERR {
		if self.hir.lhs(id) != HIR_NONE {
			self.check_expr(
				self.hir.lhs(id), if tag == HK_RES_OK { move_target } else { true }
			)
		}
		return
	}

	if tag == HK_TRY {
		self.check_try(id, move_target)
		return
	}

	if tag == HK_CLOSURE {
		self.check_closure(id, move_target)
		return
	}

	if tag == HK_INDIRECT_CALL {
		self.check_bound_method_callback(id)
		self.check_call_overlaps(id, true)

		ex := self.hir.rhs(id).to_int()
		self.check_expr(self.hir.lhs(id), false)

		for i in 0..self.hir.extra[ex].to_int() {
			arg := self.hir.extra[ex + 1 + i]
			self.check_expr(arg, false)
		}

		return
	}

	if tag == HK_CALL {
		self.check_promise_mutations(id)
		self.check_call_overlaps(id, false)

		ex := self.hir.rhs(id).to_int()
		ac := self.hir.extra[ex].to_int()
		callee := self.hir.lhs(id).to_int()
		modes := if callee < self.hir.funcs.length().to_int_wrapping() {
			self.hir.funcs[callee].param_modes.clone()
		} else {
			List[UInt32]()
		}

		if callee < self.hir.funcs.length().to_int_wrapping() {
			cname := declared_name(self.hir.funcs[callee].name)
			if cname == "or_else" and ac > 0 {
				void self.check_view_kept(self.hir.extra[ex + 1])
			}
		}

		for i in 0..ac {
			arg := self.hir.extra[ex + 1 + i]

			if (
				callee < self.hir.funcs.length().to_int_wrapping()
				and i < self.hir.funcs[callee].param_is_var.length().to_int_wrapping()
				and self.hir.funcs[callee].param_is_var[i]
			) {
				var cur = arg
				var arg_blk = HIR_NONE

				while cur != HIR_NONE and self.hir.tag(cur) == HK_BLOCK {
					arg_blk = cur

					bex := self.hir.lhs(cur).to_int()
					bcnt := self.hir.rhs(cur).to_int()
					if bcnt == 0 { break }

					cur = self.hir.extra[bex + bcnt - 1]
				}

				var entry_val = self.hir.tag(cur) == HK_MAP_ELEM_ADDR

				if arg_blk != HIR_NONE {
					ct := self.hir.tag(cur)
					if ct == HK_MAP_ELEM_ADDR { entry_val = true }

					if ct == HK_LOCAL_GET or ct == HK_LOCAL_ADDR {
						init_n := self.block_local_init(arg_blk, self.hir.lhs(cur))
						if init_n != HIR_NONE { cur = init_n }
					} else if ct == HK_MAP_ELEM_ADDR or ct == HK_LIST_ELEM_ADDR {
						elhs := self.hir.lhs(cur)

						if (
							self.hir.tag(elhs) == HK_LOCAL_GET
							or self.hir.tag(elhs) == HK_LOCAL_ADDR
						) {
							init_n := self.block_local_init(arg_blk, self.hir.lhs(elhs))
							if init_n != HIR_NONE { cur = init_n }
						}
					}
				}

				lo := self.path_root(cur)
				if lo >= 0 {
					void self.check_loop_mutate(
						lo, cur, false, self.first_field_of(cur), entry_val
					)
				}
			}

			// An argument is borrowed unless its parameter is declared `move`.
			var takes = i < modes.length().to_int_wrapping() and modes[i] == 1

			if (
				i == 0
				and callee < self.hir.funcs.length().to_int_wrapping()
				and self.hir.funcs[callee].recv_move
				and (
					self.hir.tag(arg) == HK_FIELD_GET
					or self.hir.tag(arg) == HK_LIST_GET
				)
				and self.holds_resource(self.hir.ty(arg))
			) {
				mroot := self.path_root(arg)
				var is_elem = false
				var s_cur = arg
				var psteps = List[String]()

				while s_cur != HIR_NONE {
					st := self.hir.tag(s_cur)

					if st == HK_LIST_GET {
						is_elem = true
						psteps.append("[..]")
						s_cur = self.hir.lhs(s_cur)
						continue
					}

					if st == HK_FIELD_GET {
						sty := self.hir.ty(self.hir.lhs(s_cur))
						fidx := self.hir.rhs(s_cur).to_int()

						if is_struct_ty(sty) {
							sdef := self.hir.structs[struct_idx(sty)]
							if fidx < sdef.field_names.length().to_int_wrapping() {
								psteps.append(f".{sdef.field_names[fidx]}")
							}
						}

						s_cur = self.hir.lhs(s_cur)
						continue
					}

					break
				}

				is_move_root := (
					(mroot == 0 and self.func.recv_move)
					or (
						mroot >= 0
						and mroot < self.func.param_modes.length().to_int_wrapping()
						and self.func.param_modes[mroot] == 1
					)
				)
				is_var_root := (
					not is_move_root and mroot >= 0
					and mroot < self.func.local_mut.length().to_int_wrapping()
					and self.func.local_mut[mroot]
				)

				if (
					mroot >= 0 and not self.synthetic(mroot)
					and (is_elem or is_var_root)
				) {
					rname := self.func.local_names[mroot]
					var place = rname.clone()
					var pi = psteps.length().to_int_wrapping() - 1

					while pi >= 0 {
						place += psteps[pi]
						pi -= 1
					}

					self.move_diags.append(Diagnostic(
						"ownership",
						self.hir.span(arg).clone(),
						f"cannot move the resource `{place}` out of `{rname}`: a resource cannot be cloned, and it leaves `{rname}` only when `{rname}` is a local binding or a parameter and no type on the path has a `close` of its own; use `{place}` in place, move the whole `{rname}`, or take it with `part := {place}` and refill `{place} = ...` in the next statement",
						code: "MS3000",
					))
					takes = false
				}
			}

			if takes { void self.check_view_kept(arg) }
			self.check_expr(arg, takes)
		}

		return
	}

	if tag == HK_LIST_APPEND or tag == HK_LIST_EXTEND {
		self.change(self.hir.lhs(id), id)
		self.check_expr(self.hir.rhs(id), tag == HK_LIST_APPEND)
		if tag == HK_LIST_APPEND {
			void self.check_view_kept(self.hir.rhs(id))
		}

		if self.hir.tag(self.hir.lhs(id)) == HK_LOCAL_ADDR {
			list_id := self.hir.lhs(self.hir.lhs(id))
			self.stores_look(list_id, self.hir.rhs(id), id)

			if tag == HK_LIST_APPEND {
				owner := self.looked_owner(self.hir.rhs(id))
				li := list_id.to_int()

				if owner >= 0 and li < self.list_has_held.length().to_int_wrapping() {
					if self.holds_param(owner) {
						self.list_has_held[li.to_uint64_wrapping()] = true
					} else {
						self.list_has_owned[li.to_uint64_wrapping()] = true
					}
				}
			}
		}

		return
	}

	if tag == HK_PTR_STORE or tag == HK_WRITEBACK {
		self.change(self.hir.lhs(id), id)

		p := self.path_root(self.hir.lhs(id))
		if p >= 0 {
			self.stores_look(p.to_uint32() or 0, self.hir.rhs(id), id)
		}
		void self.check_view_kept(self.hir.rhs(id))
		self.check_expr(self.hir.rhs(id), true)
		return
	}

	if tag == HK_LIST_SET {
		ex := self.hir.rhs(id).to_int()
		self.change(self.hir.lhs(id), id)
		self.check_expr(self.hir.extra[ex], false)
		self.check_expr(self.hir.extra[ex + 1], true)
		return
	}

	if tag == HK_MAP_SET {
		ex := self.hir.rhs(id).to_int()
		key := self.hir.extra[ex]
		put := self.hir.extra[ex + 1]
		diag := self.check_ops_overlaps(id, [key, put], "[]=", false, false)
		if diag != null {
			self.diags.append(diag)
		}

		// An element assignment is its own statement wherever it is nested.
		outer := self.stmt
		self.stmt = HIR_NONE
		self.change(self.hir.lhs(id), id)
		self.stmt = outer
		self.check_expr(key, true)
		self.check_expr(put, true)
		return
	}

	if tag == HK_MAP_UPDATE {
		ex := self.hir.rhs(id).to_int()
		self.change(self.hir.lhs(id), id)
		self.check_expr(self.hir.extra[ex], false)
		self.check_expr(self.hir.extra[ex + 1], true)
		self.check_expr(self.hir.extra[ex + 2], false)
		return
	}

	if tag == HK_LIST_CLEAR {
		self.change(self.hir.lhs(id), id)
		return
	}

	if tag == HK_LIST_POP or tag == HK_MAP_CLEAR {
		self.change(self.hir.lhs(id), id)
		return
	}

	if tag == HK_LIST_REMOVE or tag == HK_MAP_REMOVE {
		self.change(self.hir.lhs(id), id)
		self.check_expr(self.hir.rhs(id), false)
		return
	}

	if tag == HK_LIST_SORT_CMP {
		self.change(self.hir.lhs(id), id)
		self.check_expr(self.hir.rhs(id), false)
		return
	}

	if tag == HK_LIST_LIT {
		// Each element is taken by the list.
		ex := self.hir.lhs(id).to_int()
		for i in 0..self.hir.extra[ex].to_int() {
			self.check_expr(self.hir.extra[ex + 1 + i], true)
		}
		return
	}

	if tag == HK_IF {
		self.check_expr(self.hir.lhs(id), false)

		ex := self.hir.rhs(id).to_int()
		then_id := self.hir.extra[ex]
		else_id := self.hir.extra[ex + 1]
		before := self.state.clone()
		broken_before := self.broken.clone()
		root_before := self.root.clone()
		before_u := self.unreachable
		self.check_stmt(then_id)

		then_u := self.unreachable

		if else_id == HIR_NONE {
			if then_u {
				self.state = before
				self.broken = broken_before
				self.root = root_before
				self.unreachable = before_u
			} else if before_u {
				// Only the then path continues; state/broken/root already hold then
				// values.
				self.unreachable = false
			} else {
				for i in 0..self.broken.length().to_int_wrapping() {
					if broken_before[i] != HIR_NONE {
						self.broken[i.to_uint64_wrapping()] = broken_before[i]
					}

					// A local that names different values on the two paths owns its
					// own.
					if self.root[i] != root_before[i] {
						self.root[i.to_uint64_wrapping()] = i
					}
				}

				for i in 0..self.state.length().to_int_wrapping() {
					self.state[i.to_uint64_wrapping()] = join_state(
						self.state[i], before[i]
					)
				}
			}

			return
		}

		if then_u {
			self.state = before
			self.broken = broken_before
			self.root = root_before
			self.unreachable = before_u
			self.check_stmt(else_id)
			return
		}

		after_then := self.state.clone()
		broken_then := self.broken.clone()
		root_then := self.root.clone()
		self.root = root_before
		self.broken = broken_before
		self.state = before
		self.unreachable = before_u
		self.check_stmt(else_id)

		if self.unreachable {
			// Only the then path continues.
			self.state = after_then
			self.broken = broken_then
			self.root = root_then
			self.unreachable = false
		} else {
			for i in 0..self.broken.length().to_int_wrapping() {
				if self.broken[i] == HIR_NONE {
					self.broken[i.to_uint64_wrapping()] = broken_then[i]
				}

				// A local that names different values on the two paths owns its own.
				if self.root[i] != root_then[i] {
					self.root[i.to_uint64_wrapping()] = i
				}
			}

			for i in 0..self.state.length().to_int_wrapping() {
				self.state[i.to_uint64_wrapping()] = join_state(
					after_then[i], self.state[i]
				)
			}
		}

		return
	}

	if tag == HK_MATCH {
		scrut := self.hir.lhs(id)
		self.check_expr(scrut, false)

		scrut_root := self.path_root(scrut)
		ex := self.hir.rhs(id).to_int()
		arm_count := self.hir.extra[ex].to_int()
		before := self.state.clone()
		root_before := self.root.clone()
		var joined_state = List[UInt8]()
		var any_reachable = false
		var at = ex + 1

		for _arm in 0..arm_count {
			bc := self.hir.extra[at + 2].to_int()
			body := self.hir.extra[at + 3 + bc * 2]
			self.state = before.clone()
			self.root = root_before.clone()
			self.unreachable = false

			for b in 0..bc {
				lid := self.hir.extra[at + 3 + b * 2].to_int()

				if lid >= 0 and lid < self.state.length().to_int_wrapping() {
					self.state[lid.to_uint64_wrapping()] = OWN_LIVE
					self.scope[lid.to_uint64_wrapping()] = self.depth + 1
					self.def_at[lid.to_uint64_wrapping()] = id

					if (
						scrut_root >= 0
						and scrut_root < self.root.length().to_int_wrapping()
					) {
						sr := self.root[scrut_root]
						scrut_later := (
							sr < self.last_use.length().to_int_wrapping()
							and self.last_use[sr] > self.clock
						)
						if self.views[sr] or (scrut_later and not self.synthetic(sr)) {
							self.views[lid.to_uint64_wrapping()] = true
						}
						self.root[lid.to_uint64_wrapping()] = sr
					}
				}
			}

			if self.hir.tag(body) == HK_BLOCK {
				bex := self.hir.lhs(body).to_int()
				bcnt := self.hir.rhs(body).to_int()
				self.depth += 1

				for si in 0..bcnt {
					st := self.hir.extra[bex + si]

					if si == bcnt - 1 and move_target {
						if not self.check_view_kept(st) {
							self.check_expr(st, true)
						} else {
							self.check_expr(st, false)
						}
					} else {
						self.check_stmt(st)
					}
				}

				self.depth -= 1
			} else if move_target and self.check_view_kept(body) {
				self.check_expr(body, false)
			} else {
				self.check_expr(body, move_target)
			}

			if not self.unreachable {
				if not any_reachable {
					joined_state = self.state.clone()
					any_reachable = true
				} else {
					for i in 0..joined_state.length().to_int_wrapping() {
						joined_state[i.to_uint64_wrapping()] = join_state(
							joined_state[i], self.state[i]
						)
					}
				}
			}

			at += 4 + bc * 2
		}

		self.root = root_before

		if any_reachable {
			self.state = joined_state
			self.unreachable = false
		} else {
			self.state = before
			self.unreachable = true
		}

		return
	}

	if tag == HK_BLOCK {
		self.check_block(id, move_target)
	}
}

// A loop body: a non-copy local live before the loop that the body moves without
// giving it a new value would be unavailable on the next iteration.
fn var OwnChecker.check_loop(body UInt32, item Int) Void {
	before := self.state.clone()
	root_before := self.root.clone()
	prev_brk := self.stmt_exits_break
	prev_ret := self.stmt_exits_return
	self.stmt_exits_break = false
	self.stmt_exits_return = false
	self.loop_depths.append(self.depth)
	self.check_block(body)
	void self.loop_depths.pop()
	self.stmt_exits_break = prev_brk
	self.stmt_exits_return = prev_ret

	// The loop variable is a fresh value on every iteration.
	if item >= 0 { self.state[item.to_uint64_wrapping()] = OWN_LIVE }
	for i in 0..self.root.length().to_int_wrapping() {
		if self.root[i] != root_before[i] { self.root[i.to_uint64_wrapping()] = i }
	}

	if self.unreachable {
		// The body always leaves the loop, so there is no next iteration.
		self.state = before
		self.unreachable = false
		return
	}

	for i in 0..self.state.length().to_int_wrapping() {
		if self.copies(self.func.local_types[i]) { continue }

		self.state[i.to_uint64_wrapping()] = join_state(before[i], self.state[i])
	}
}

fn var OwnChecker.check_block(block_id UInt32, move_last Bool = false) Void {
	if self.hir.rhs(block_id) >= 2 {
		bex0 := self.hir.lhs(block_id).to_int()
		s0 := self.hir.extra[bex0]
		s1 := self.hir.extra[bex0 + 1]

		if self.hir.tag(s0) == HK_LOCAL_DEF and self.hir.tag(s1) == HK_LOCAL_DEF {
			l0 := self.hir.lhs(s0).to_int()
			l1 := self.hir.lhs(s1).to_int()

			if (
				l0 < self.func.local_names.length().to_int_wrapping()
				and l1 < self.func.local_names.length().to_int_wrapping()
				and self.func.local_names[l0].starts_with("__lho_s_")
				and self.func.local_names[l1].starts_with("__lho_f_")
			) {
				recv_val := self.hir.rhs(s0)
				fn_h := self.hir.rhs(s1)
				recv_root := self.path_root(recv_val)

				if recv_root >= 0 and recv_root < self.root.length().to_int_wrapping() {
					var cmap = Map[Int, UInt32]()
					for ci in 0..self.closure_of.length().to_int_wrapping() {
						if self.closure_of[ci] != HIR_NONE {
							cmap[ci] = self.closure_of[ci]
						}
					}

					var cl = HIR_NONE

					if self.hir.tag(fn_h) == HK_CLOSURE {
						cl = fn_h
					} else {
						lo := unwrap_local(self.hir, fn_h)
						if lo >= 0 and cmap.contains(lo) {
							cl = cmap[lo]
						}
					}

					if cl != HIR_NONE {
						var visited = Set[UInt32]()
						hw := closure_mutated_locals(
							self.hir, cmap, self.cf.mutates, self.cf.calls_env, cl,
							visited
						)
						if hw.contains(self.root[recv_root]) {
							record_error(
								self.hir,
								self.diags,
								block_id,
								f"the receiver `{self.path_text(recv_val)}` of `for_each` is moved or changed in place but overlaps the closure at {where(self.hir, self.tables, fn_h)}; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables or clone one first",
							)
						}
					}
				}
			}
		}
	}

	if block_id == HIR_NONE { return }

	ex := self.hir.lhs(block_id).to_int()
	count := self.hir.rhs(block_id).to_int()
	prev_brk := self.stmt_exits_break
	prev_ret := self.stmt_exits_return
	self.depth += 1

	var last_brk = -1
	var last_ret = -1

	for j in 0..count {
		t := self.hir.tag(self.hir.extra[ex + j])
		if t == HK_BREAK { last_brk = j }
		if t == HK_RETURN { last_ret = j }
	}

	prev_exit := self.exit_clock
	prev_resume := self.exit_resume
	last_exit := if last_ret >= 0 { last_ret } else { last_brk }

	for i in 0..count {
		self.stmt_exits_break = prev_brk or (i < last_brk)
		self.stmt_exits_return = prev_ret or (i < last_ret)

		if i < last_exit {
			self.exit_clock = self.block_exit_prev.get(block_id) or -1
			self.exit_resume = if last_ret >= 0 or self.active_loop_nodes.is_empty() {
				-1
			} else {
				self.loop_end.get(
					self.active_loop_nodes[
						self.active_loop_nodes.length() - 1
					]
				) or -1
			}
		} else {
			self.exit_clock = prev_exit
			self.exit_resume = prev_resume
		}

		st := self.hir.extra[ex + i]

		if move_last and i == count - 1 and self.hir.tag(st) == HK_MATCH {
			self.check_expr(st, true)
		} else {
			self.check_stmt(st)
		}

		if i == last_exit { self.block_exit[block_id] = self.clock }
	}

	self.exit_resume = prev_resume
	self.exit_clock = prev_exit
	self.stmt_exits_break = prev_brk
	self.stmt_exits_return = prev_ret
	self.depth -= 1
}

// The root owner local of a scope-close statement, or -1 if `stmt` is not a scope
// close.
fn OwnChecker.scope_close_root(stmt UInt32) Int {
	if not self.hir.scope_closes.contains(stmt) { return -1 }

	call := self.hir.lhs(stmt)
	ex := self.hir.rhs(call).to_int()
	recv := self.hir.extra[ex + 1]
	if self.hir.tag(recv) != HK_LOCAL_GET and self.hir.tag(recv) != HK_LOCAL_ADDR {
		return -1
	}

	lo := self.hir.lhs(recv).to_int()
	if lo >= self.state.length().to_int_wrapping() { return -1 }

	return self.root[lo]
}

fn var OwnChecker.check_stmt(id UInt32) Void {
	if id == HIR_NONE { return }

	tag := self.hir.tag(id)

	if tag == HK_BLOCK {
		if self.hir.scope_closes.contains(id) { return }

		self.check_block(id)
		return
	}

	if tag == HK_LOCAL_DEF {
		lid := self.hir.lhs(id)
		self.scope[lid.to_int().to_uint64_wrapping()] = self.depth
		self.def_at[lid.to_int().to_uint64_wrapping()] = id
		if self.closure_at != HIR_NONE and self.takes_from_env(self.hir.rhs(id)) {
			self.captured[lid.to_int().to_uint64_wrapping()] = true
		}
		self.note_env_field(lid, self.hir.rhs(id))
		if self.hir.tag(self.hir.rhs(id)) == HK_CLOSURE {
			self.closure_of[lid.to_int().to_uint64_wrapping()] = self.hir.rhs(id)
		}
		if self.bind_entry(lid, self.hir.rhs(id), id) { return }

		if self.var_takes(lid, self.hir.rhs(id), is_def: true) {
			self.reported_held.add(id)
			self.reported_held.add(self.hir.rhs(id))
			self.check_expr(self.hir.rhs(id), false)
			self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
			return
		}

		// A capture is its own value inside the closure body, apart from the others.
		if (
			self.env_field[lid.to_int()] < 0
			and self.bind_view(lid, self.hir.rhs(id), id, true)
		) {
			return
		}

		rhs := self.hir.rhs(id)
		is_ret := self.func.local_names[lid.to_int()] == "__ret"

		// A name bound to `place or d` looks at the place, as `place` alone would.
		// A desugared `__ret` temporary moves its value just like `return` does.
		lhs_tag := if self.hir.tag(rhs) == HK_NULLABLE_OR {
			self.hir.tag(self.hir.lhs(rhs))
		} else {
			0
		}
		looks := if is_ret {
			self.is_ref_result() and self.hir.tag(rhs) != HK_NULLABLE_OR
		} else {
			(
				(
					self.hir.tag(rhs) == HK_NULLABLE_OR
					and (
						lhs_tag == HK_FIELD_GET or lhs_tag == HK_LIST_GET
						or lhs_tag == HK_MAP_GET
					)
				)
				or self.hir.tag(rhs) == HK_CLOSURE
				or self.synthetic(lid.to_int())
			)
		}

		if is_ret {
			if (
				self.closure_at == HIR_NONE and self.hir.tag(rhs) == HK_BLOCK
				and self.block_first_temp_init(rhs, "__go_i_") != HIR_NONE
				and self.holds_resource(self.hir.ty(rhs)) and self.hir.rhs(rhs) > 0
			) {
				bex := self.hir.lhs(rhs).to_int()
				bcnt := self.hir.rhs(rhs).to_int()
				var last = self.hir.extra[bex + bcnt - 1]
				if self.hir.tag(last) == HK_EXPR_STMT {
					last = self.hir.lhs(last)
				}

				if (
					self.hir.tag(last) == HK_NULLABLE_OR
					and self.hir.tag(self.hir.lhs(last)) == HK_LIST_GET_OPT
				) {
					recv_text := self.path_text(self.hir.lhs(self.hir.lhs(last)))
					record_error(
						self.hir,
						self.diags,
						rhs,
						f"`{recv_text}.get_or(..)` reads an element that `{recv_text}` keeps, and this position would close it a second time; use it in place",
					)
				}
			}

			self.returning = true
		}

		self.check_expr(rhs, not looks)
		if is_ret { self.returning = false }
		self.root[lid.to_int().to_uint64_wrapping()] = lid.to_int()
		self.broken[lid.to_int().to_uint64_wrapping()] = HIR_NONE
		self.state[lid.to_int().to_uint64_wrapping()] = OWN_LIVE
		return
	}

	if tag == HK_LOCAL_SET {
		lid := self.hir.lhs(id)
		idx := lid.to_int()

		// Assigning to an entry binding writes through to the place it borrows.
		if idx < self.mutable.length().to_int_wrapping() and self.mutable[idx] {
			self.check_expr(self.hir.rhs(id), true)
			self.use_local(id, lid, false)
			return
		}

		viewed := (
			self.hir.rhs(id) != HIR_NONE
			and self.hir.tag(self.hir.rhs(id)) == HK_LOCAL_GET
			and not self.cloned[self.hir.rhs(id).to_int()]
		)
		void self.check_loop_mutate(idx, id, true)
		self.reassigning = idx

		if self.check_view_kept(self.hir.rhs(id), self.synthetic(idx)) {
			self.check_expr(self.hir.rhs(id), false)
		} else if (
			(
				self.hir.tag(self.hir.rhs(id)) == HK_CALL
				or self.hir.tag(self.hir.rhs(id)) == HK_NULLABLE_OR
			)
			and self.var_takes(lid, self.hir.rhs(id))
		) {
			self.reported_held.add(id)
			self.reported_held.add(self.hir.rhs(id))
			self.check_expr(self.hir.rhs(id), false)
		} else if not viewed {
			self.check_expr(self.hir.rhs(id), true)
		}

		self.reassigning = -1
		self.stores_look(lid, self.hir.rhs(id), id)
		if viewed and self.bind_view(lid, self.hir.rhs(id), id, false) { return }

		self.root[idx.to_uint64_wrapping()] = idx
		self.broken[idx.to_uint64_wrapping()] = HIR_NONE
		self.state[idx.to_uint64_wrapping()] = OWN_LIVE
		return
	}

	if tag == HK_BREAK or tag == HK_CONTINUE {
		self.unreachable = true
		return
	}

	if tag == HK_RETURN {
		// A `&` result looks at what it returns, but `x or d` takes its operand; any
		// other result is a new owner.
		value := self.hir.lhs(id)
		vnode := self.unwrap_view_expr(value)
		vtag := self.hir.tag(value)
		vty := self.hir.ty(value)

		if (
			self.closure_at == HIR_NONE and vtag == HK_MAP_GET
			and self.holds_resource(vty)
		) {
			recv_text := self.path_text(self.hir.lhs(value))
			record_error(
				self.hir,
				self.diags,
				value,
				f"`{recv_text}.get(..)` reads an element that `{recv_text}` keeps, and this position would close it a second time; use it in place",
			)
			self.reported_result = true
		} else if (
			self.closure_at == HIR_NONE and vtag == HK_BLOCK
			and self.block_first_temp_init(value, "__go_i_") != HIR_NONE
			and self.holds_resource(vty) and self.hir.rhs(value) > 0
		) {
			bex := self.hir.lhs(value).to_int()
			bcnt := self.hir.rhs(value).to_int()
			var last = self.hir.extra[bex + bcnt - 1]
			if self.hir.tag(last) == HK_EXPR_STMT {
				last = self.hir.lhs(last)
			}

			if (
				self.hir.tag(last) == HK_NULLABLE_OR
				and self.hir.tag(self.hir.lhs(last)) == HK_LIST_GET_OPT
			) {
				recv_text := self.path_text(self.hir.lhs(self.hir.lhs(last)))
				record_error(
					self.hir,
					self.diags,
					value,
					f"`{recv_text}.get_or(..)` reads an element that `{recv_text}` keeps, and this position would close it a second time; use it in place",
				)
				self.reported_result = true
			}
		} else if (
			self.closure_at == HIR_NONE and vtag == HK_NULLABLE_OR
			and self.hir.tag(self.hir.lhs(value)) == HK_FIELD_GET
			and not self.copies(vty)
			and (self.holds_resource(vty) or self.is_iface(vty))
		) {
			path := self.path_text(self.hir.lhs(value))
			record_error(
				self.hir,
				self.diags,
				value,
				f"cannot move `{path} or ..` out: it is read in place from `{path}`, which keeps it; it has one owner and no `clone`, so use it in place or move `{path}` itself",
			)
			self.reported_result = true
		} else if (
			self.closure_at == HIR_NONE
			and is_lent_collection_op(self.native_view_op(vnode))
			and self.check_view_kept(value)
		) {
			self.reported_result = true
		} else if self.closure_at != HIR_NONE {
			self.closure_result(value, self.closure_at, HIR_NONE)
		} else if not self.is_ref_result() {
			self.result_part(value)
		} else {
			self.ref_result(value)
		}

		views := (
			(self.is_ref_result() and self.hir.tag(value) != HK_NULLABLE_OR)
			or self.reported_result
		)
		self.returning = true
		self.check_expr(value, not views)
		self.returning = false
		self.unreachable = true
		return
	}

	if tag == HK_WHILE {
		self.check_expr(self.hir.lhs(id), false)
		self.check_loop(self.hir.rhs(id), -1)
		return
	}

	if tag == HK_FOR_LIST {
		ex := self.hir.rhs(id).to_int()
		iter_expr := self.hir.extra[ex]
		self.check_expr(iter_expr, false)

		item := self.hir.lhs(id).to_int()
		self.state[item.to_uint64_wrapping()] = OWN_LIVE

		// The items of a list (or lent view like `m.keys()` / `m.values()`) someone
		// else owns are theirs.
		iter_view := self.unwrap_view_expr(iter_expr)
		iter_target := if iter_view != HIR_NONE {
			self.native_view_src(iter_view)
		} else if (
			self.hir.tag(iter_expr) == HK_MAP_GET
			or self.hir.tag(iter_expr) == HK_MAP_ENTRIES
		) {
			self.hir.lhs(iter_expr)
		} else {
			iter_expr
		}
		listed := self.path_root(iter_target)
		later := (
			listed >= 0 and self.last_use.length() > 0
			and self.last_use[self.root[listed]] > (self.loop_end.get(id) or 0)
		)
		outer_loop := (
			listed >= 0
			and not self.loop_depths.is_empty()
			and self.scope[self.root[listed]] <= self.loop_depths[
				self.loop_depths.length() - 1
			]
		)
		self.views[item.to_uint64_wrapping()] = (
			listed >= 0
			and (
				self.views[self.root[listed]] or later or outer_loop
				or self.hir.tag(iter_expr) == HK_MAP_ENTRIES
			)
		)
		self.scope[item.to_uint64_wrapping()] = self.depth + 1
		self.def_at[item.to_uint64_wrapping()] = id
		self.item_of_local[item.to_uint64_wrapping()] = listed >= 0
		if listed >= 0 { self.item_src[item.to_uint64_wrapping()] = self.root[listed] }

		pushed_loop := listed >= 0 and not self.cloned[iter_expr.to_int()]

		if pushed_loop {
			self.active_loops.append(self.root[listed])
			self.active_loop_nodes.append(id)
			self.active_loop_depths.append(
				(self.loop_depths.length() + 1).to_int_wrapping()
			)
			self.active_loop_fields.append(self.first_field_of(iter_target))
			self.active_loop_items.append(item)
			self.active_loop_keys.append(
				iter_view != HIR_NONE and self.native_view_op(
					iter_view
				) == "keys"
			)
		}

		self.check_loop(self.hir.extra[ex + 1], item)

		if pushed_loop {
			void self.active_loops.pop()
			void self.active_loop_nodes.pop()
			void self.active_loop_depths.pop()
			void self.active_loop_fields.pop()
			void self.active_loop_items.pop()
			void self.active_loop_keys.pop()
		}

		self.ends[id] = self.clock
		return
	}

	if tag == HK_FOR_RANGE {
		ex := self.hir.rhs(id).to_int()
		self.check_expr(self.hir.extra[ex], false)
		self.check_expr(self.hir.extra[ex + 1], false)
		self.check_loop(self.hir.extra[ex + 2], -1)
		return
	}

	if tag == HK_EXPR_STMT {
		close_root := self.scope_close_root(id)

		if close_root >= 0 {
			st := self.state[close_root]

			// A local that no path gave a value, or whose value left on every path
			// (`connection` of an `if connection := result` that was not taken), has
			// nothing to close.
			if st == OWN_MOVED or st == OWN_UNINIT or st == OWN_MAYBE_MOVED {
				return
			}
		}

		self.closing = self.hir.scope_closes.contains(id)
		self.stmt = id
		self.check_expr(self.hir.lhs(id), false)
		self.stmt = HIR_NONE
		self.closing = false
		return
	}

	if self.hir.scope_closes.contains(id) { return }

	self.check_expr(id, false)
}

fn check_func_ownership(
	hir &HirModule, func &HirFunc, var diags, move_diags &List[Diagnostic],
	tables &List[LineTable], sources &List[String], cloned &List[Bool],
	closures &Map[UInt32, UInt32], resources &List[Bool], cf &ClosureFacts,
	captured_vars &Set[UInt32], parks &List[Bool], flow_ctx &FlowContext
) FnOwnFacts {
	if (
		func.is_extern or func.abstract_self
		or (func.local_types.is_empty() and not func.param_types.is_empty())
	) {
		return FnOwnFacts(func.id, [], [], [])
	}

	if func.body == HIR_NONE {
		if (
			func.ret_borrow and not func.name.starts_with("__")
			and not func.param_modes.any(m => m == 2)
			and not func.param_is_var.any(v => v)
		) {
			var ref_sp = func.span.clone()

			if (
				(not func.param_names.is_empty() and func.param_names[0] == "self")
				or declared_name(func.name).contains("__")
			) {
				fidx := ref_sp.file.to_int()

				if fidx < sources.length().to_int_wrapping() {
					src := sources[fidx]
					var p = ref_sp.start.to_int()
					lim := if ref_sp.end.to_int() < src.length().to_int_wrapping() {
						ref_sp.end.to_int()
					} else {
						src.length().to_int_wrapping()
					}
					while (
						p < lim and src.view_bytes()[p] != 46
						and src.view_bytes()[p] != 40
					) {
						p += 1
					}

					if p < lim and src.view_bytes()[p] == 46 {
						ms_start := (p + 1).to_uint32() or ref_sp.start
						ref_sp = Span(ref_sp.file, ms_start, ref_sp.end)
					}
				}
			}

			diags.append(Diagnostic(
				phase: "ownership",
				span: ref_sp,
				message: "a `&` result points into an argument; mark that argument `hold`, or return an owned value",
				code: "MS3000",
			))
		}

		return FnOwnFacts(func.id, [], [], [])
	}

	// Two walks: the first learns where each local is last used and where each loop
	// ends; the second reports with that knowledge.
	var last_use = List[Int]()
	var loop_end = Map[UInt32, Int]()
	var field_last = Map[String, Int]()
	var field_uses = Map[String, List[Int]]()
	var whole_uses = Map[Int, List[Int]]()
	var block_exit = Map[UInt32, Int]()
	var whole_last = List[Int]()
	var last_by = List[Int]()
	var reported_try = Set[UInt32]()
	var reported_held = Set[UInt32]()
	var reported_loop_mut = Set[UInt32]()

	for pass in 0..2 {
		var state = func.local_types.map(t => OWN_UNINIT)
		var views = func.local_types.map(t => false)
		var root = (0..func.local_types.length().to_int_wrapping()).map(i => i)

		for i in 0..func.param_names.length().to_int_wrapping() {
			is_var := (
				i < func.param_is_var.length().to_int_wrapping()
				and func.param_is_var[i]
			)
			mode := if i < func.param_modes.length().to_int_wrapping() {
				func.param_modes[i]
			} else {
				0
			}
			views[i.to_uint64_wrapping()] = (
				not func.param_modes.is_empty() and not is_var and mode != 1
				and not is_fn_ty(func.param_types[i])
			)
			state[i.to_uint64_wrapping()] = OWN_LIVE
		}

		var checker = OwnChecker(
			hir: hir, cloned: cloned, resources: resources, tables: tables,
			sources: sources, func: func, cf: cf, state: state,
			diags: List[Diagnostic](), moved_at: func.local_types.map(t => HIR_NONE),
			views: views, root: root, bound_at: func.local_types.map(t => HIR_NONE),
			broken: func.local_types.map(t => HIR_NONE),
			broke_by_move: func.local_types.map(t => false),
			seen: func.local_types.map(t => 0), last_use: last_use.clone(),
			seen_by: func.local_types.map(t => 0), last_by: last_by.clone(),
			field_last: field_last.clone(), whole_seen: func.local_types.map(t => 0),
			whole_last: whole_last.clone(), loop_end: loop_end.clone(),
			ends: Map[UInt32, Int](), captured: func.local_types.map(t => false),
			scope: func.local_types.map(t => 0),
			def_at: func.local_types.map(t => HIR_NONE),
			item_of_local: func.local_types.map(t => false),
			mutable: func.local_types.map(t => false),
			item_src: func.local_types.map(t => -1),
			env_field: func.local_types.map(t => -1),
			closure_of: func.local_types.map(t => HIR_NONE),
			probe_of: func.local_types.map(t => -1),
			closure_at: closures.get(func.id) or HIR_NONE,
			list_has_held: func.local_types.map(t => false),
			list_has_owned: func.local_types.map(t => false)
		)
		checker.field_uses_prev = field_uses.clone()
		checker.whole_uses_prev = whole_uses.clone()
		checker.block_exit_prev = block_exit.clone()

		if (
			checker.closure_at == HIR_NONE and not checker.func.is_extern
			and checker.is_ref_result() and not checker.has_held_param()
			and not checker.func.name.starts_with("__")
		) {
			checker.reported_result = true

			var ref_sp = checker.func.span.clone()

			if (
				(
					not checker.func.param_names.is_empty()
					and checker.func.param_names[0] == "self"
				)
				or declared_name(checker.func.name).contains("__")
			) {
				fidx := ref_sp.file.to_int()

				if fidx < sources.length().to_int_wrapping() {
					src := sources[fidx]
					var p = ref_sp.start.to_int()
					lim := if ref_sp.end.to_int() < src.length().to_int_wrapping() {
						ref_sp.end.to_int()
					} else {
						src.length().to_int_wrapping()
					}
					while (
						p < lim and src.view_bytes()[p] != 46
						and src.view_bytes()[p] != 40
					) {
						p += 1
					}

					if p < lim and src.view_bytes()[p] == 46 {
						ms_start := (p + 1).to_uint32() or ref_sp.start
						ref_sp = Span(ref_sp.file, ms_start, ref_sp.end)
					}
				}
			}

			checker.diags.append(Diagnostic(
				phase: "ownership",
				span: ref_sp,
				message: "a `&` result points into an argument; mark that argument `hold`, or return an owned value",
				code: "MS3000",
			))
		}

		if (
			checker.closure_at == HIR_NONE and not checker.func.is_extern
			and not checker.func.name.starts_with("__")
			and not checker.func.name.contains("__M")
		) {
			for pi in 0..checker.func.param_names.length().to_int_wrapping() {
				if (
					pi < checker.func.param_modes.length().to_int_wrapping()
					and checker.func.param_modes[pi] == 2
					and is_fn_ty(checker.func.param_types[pi])
				) {
					pname := checker.func.param_names[pi]
					checker.move_diags.append(Diagnostic(
						phase: "ownership",
						span: param_span(
							sources, checker.func.span, pname
						),
						message: f"`&fn` does not exist, so `{pname}` takes no `hold`; write `{pname} fn(...) Type` (or `move` if the body keeps it)",
						code: "MS3000",
					))
				}
			}
		}

		checker.check_block(checker.func.body)

		if checker.borrowed_return_node != HIR_NONE {
			if checker.owned_return_node != HIR_NONE {
				at := where(hir, tables, checker.borrowed_return_node)
				record_error(
					checker.hir,
					checker.diags,
					checker.owned_return_node,
					f"this function returns a reference into its arguments at {at} but a new value here; return `.clone()` of the part there, or build a new value on every path",
				)
			} else if checker.borrowed_return_is_hold {
				checker.diags.append(Diagnostic(
					phase: "ownership",
					span: checker.func.span.clone(),
					message: "the result is a part of a `hold` argument but its type is an owned value; write `&` before the result type to return the part, or return a `.clone()`",
					code: "MS3000",
				))
			}
		}

		if pass == 0 {
			last_use = checker.seen.clone()
			last_by = checker.seen_by.clone()
			field_last = checker.field_seen.clone()
			field_uses = checker.field_uses.clone()
			whole_uses = checker.whole_uses.clone()
			block_exit = checker.block_exit.clone()
			whole_last = checker.whole_seen.clone()
			loop_end = checker.ends.clone()
			continue
		}

		reported_try = checker.reported_try.clone()
		reported_held = checker.reported_held.clone()
		reported_loop_mut = checker.reported_loop_mut.clone()
		diags.extend(checker.diags)
		move_diags.extend(checker.move_diags)
	}

	closure_at := closures.get(func.id) or HIR_NONE
	flow := build_with_context(hir, func, flow_ctx, cf.mutates, closure_at)
	graph := analyze(flow)
	moved := check_moves(
		hir, func, flow, graph, tables, closure_at, reported_try, reported_held,
		cf.mutates, cf.calls_env, captured_vars, cloned, resources, sources,
		reported_loop_mut
	)
	if not moved.diags.is_empty() {
		move_diags.extend(moved.diags)
	}
	return plan_drops(hir, func, flow, graph, parks)
}

// Records which environment fields of each closure capture a `var` binding (including
// transitively through enclosing closures).
fn collect_captured_vars(hir &HirModule) Map[UInt32, Set[UInt32]] {
	var by_fn = Map[UInt32, Set[UInt32]]()
	var owner_fn = Map[UInt32, UInt32]()

	for f in hir.funcs {
		if f.is_extern or f.body == HIR_NONE { continue }

		mark_closure_owners(hir, f.body, f.id, owner_fn)
	}

	for _pass in 0..3 {
		for cl_id in owner_fn.keys() {
			parent_fid := owner_fn[cl_id]
			pf := hir.funcs[parent_fid.to_int()]
			child_fid := hir.lhs(cl_id)
			parent_vars := if by_fn.contains(parent_fid) {
				by_fn[parent_fid].clone()
			} else {
				Set[UInt32]()
			}
			caps := closure_captures(hir, cl_id)

			for idx in 0..caps.length().to_int_wrapping() {
				lo := unwrap_local(hir, caps[idx])
				if lo < 0 or lo >= pf.local_mut.length().to_int_wrapping() { continue }

				var is_var = pf.local_mut[lo]

				if not is_var and not parent_vars.is_empty() {
					ef := find_env_field(hir, pf.body, lo.to_uint32() or 0)
					if ef >= 0 and parent_vars.contains(ef.to_uint32() or 0) {
						is_var = true
					}
				}

				if is_var {
					var s = if by_fn.contains(child_fid) {
						by_fn[child_fid].clone()
					} else {
						Set[UInt32]()
					}
					s.add(idx.to_uint32() or 0)
					by_fn[child_fid] = s
				}
			}
		}
	}

	return by_fn
}

fn find_env_field(hir &HirModule, block, local UInt32) Int {
	if block == HIR_NONE or hir.tag(block) != HK_BLOCK { return -1 }

	ex := hir.lhs(block).to_int()
	count := hir.rhs(block).to_int()

	for i in 0..count {
		st := hir.extra[ex + i]
		if hir.tag(st) != HK_LOCAL_DEF or hir.lhs(st) != local { continue }

		rhs := hir.rhs(st)
		if rhs == HIR_NONE or hir.tag(rhs) != HK_FIELD_GET { continue }

		env := hir.lhs(rhs)
		if hir.tag(env) == HK_LOCAL_GET and hir.lhs(env) == 0 {
			return hir.rhs(rhs).to_int()
		}
	}

	return -1
}

fn mark_closure_owners(
	hir &HirModule, id, fid UInt32, var owner_fn &Map[UInt32, UInt32]
) Void {
	if id == HIR_NONE { return }

	tag := hir.tag(id)

	if tag == HK_CLOSURE {
		owner_fn[id] = fid
		return
	}

	if tag == HK_BLOCK {
		ex := hir.lhs(id).to_int()
		for i in 0..hir.rhs(id).to_int() {
			mark_closure_owners(hir, hir.extra[ex + i], fid, owner_fn)
		}
		return
	}

	if tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET {
		mark_closure_owners(hir, hir.rhs(id), fid, owner_fn)
		return
	}

	if (
		tag == HK_RETURN or tag == HK_EXPR_STMT or tag == HK_TRY
		or tag == HK_NULLABLE_WRAP or tag == HK_RES_OK or tag == HK_RES_ERR
	) {
		mark_closure_owners(hir, hir.lhs(id), fid, owner_fn)
		return
	}

	if tag == HK_CALL or tag == HK_INDIRECT_CALL or tag == HK_STRUCT_INIT {
		if tag == HK_INDIRECT_CALL {
			mark_closure_owners(hir, hir.lhs(id), fid, owner_fn)
		}

		ex := hir.rhs(id).to_int()
		for i in 0..hir.extra[ex].to_int() {
			mark_closure_owners(hir, hir.extra[ex + 1 + i], fid, owner_fn)
		}
		return
	}

	if tag == HK_LIST_LIT {
		ex := hir.lhs(id).to_int()
		for i in 0..hir.extra[ex].to_int() {
			mark_closure_owners(hir, hir.extra[ex + 1 + i], fid, owner_fn)
		}
		return
	}

	if tag == HK_IF {
		mark_closure_owners(hir, hir.lhs(id), fid, owner_fn)

		ex := hir.rhs(id).to_int()
		mark_closure_owners(hir, hir.extra[ex], fid, owner_fn)
		mark_closure_owners(hir, hir.extra[ex + 1], fid, owner_fn)
		return
	}

	if tag == HK_WHILE {
		mark_closure_owners(hir, hir.lhs(id), fid, owner_fn)
		mark_closure_owners(hir, hir.rhs(id), fid, owner_fn)
		return
	}

	if tag == HK_FOR_LIST {
		ex := hir.rhs(id).to_int()
		mark_closure_owners(hir, hir.extra[ex], fid, owner_fn)
		mark_closure_owners(hir, hir.extra[ex + 1], fid, owner_fn)
		return
	}

	if tag == HK_FOR_RANGE {
		ex := hir.rhs(id).to_int()
		mark_closure_owners(hir, hir.extra[ex + 2], fid, owner_fn)
	}
}

OWN_MAX_WORKERS Int := 8
OWN_MIN_PARALLEL Int := 32

fn u32_list_eq(a, b &List[UInt32]) Bool {
	if a.length() != b.length() { return false }

	for i in 0..a.length().to_int_wrapping() {
		if a[i] != b[i] { return false }
	}
	return true
}

type IndexedDiag {
	idx, ord Int
	diag Diagnostic
}

type OwnBatchResult {
	indices List[Int]
	funcs List[FnOwnFacts]
	borrow_diags List[IndexedDiag]
	move_diags List[IndexedDiag]
	abs_borrow_diags List[IndexedDiag]
	abs_move_diags List[IndexedDiag]
}

fn append_indexed_diags(fi Int, src List[Diagnostic], var dst &List[IndexedDiag]) Void {
	for i in 0..src.length().to_int_wrapping() {
		dst.append(IndexedDiag(idx: fi, ord: i, diag: src[i].clone()))
	}
}

fn sort_and_collect_diags(items List[IndexedDiag], var out &List[Diagnostic]) Void {
	if items.is_empty() { return }

	var sorted = items
	if sorted.length() > 1 {
		sorted.sort(
			(
				a, b
			) => if a.idx != b.idx { a.idx - b.idx } else { a.ord - b.ord }
		)
	}
	for item in sorted {
		out.append(item.diag.clone())
	}
}

fn check_own_batch(
	hir &HirModule, tables &List[LineTable], sources &List[String],
	closures &Map[UInt32, UInt32], resources &List[Bool], cf &ClosureFacts,
	captured_vars_by_fn &Map[UInt32, Set[UInt32]], parks &List[Bool],
	flow_ctx &FlowContext, start, stride Int
) OwnBatchResult {
	n := hir.funcs.length()
	cap := (n.to_int_wrapping() - start + stride - 1) / stride
	var indices = List[Int](reserve: cap.to_uint64_wrapping())
	var funcs = List[FnOwnFacts](reserve: cap.to_uint64_wrapping())
	var borrow_diags = List[IndexedDiag]()
	var move_diags = List[IndexedDiag]()
	var abs_borrow_diags = List[IndexedDiag]()
	var abs_move_diags = List[IndexedDiag]()
	var fi = start

	while fi < n.to_int_wrapping() {
		f := hir.funcs[fi]
		var fn_borrow = List[Diagnostic]()
		var fn_move = List[Diagnostic]()
		facts := check_func_ownership(
			hir, f, fn_borrow, fn_move, tables, sources, flow_ctx.cloned, closures,
			resources, cf, captured_vars_by_fn.get(f.id) or Set[UInt32](), parks,
			flow_ctx
		)
		if fn_move.length() > 1 {
			fn_move.sort(
				(a, b) => if a.span.file != b.span.file {
					a.span.file.to_int() - b.span.file.to_int()
				} else {
					a.span.start.to_int() - b.span.start.to_int()
				}
			)
		}
		indices.append(fi)
		funcs.append(facts)

		if f.is_abstract {
			if not fn_borrow.is_empty() {
				append_indexed_diags(fi, fn_borrow, abs_borrow_diags)
			}
			if not fn_move.is_empty() {
				append_indexed_diags(fi, fn_move, abs_move_diags)
			}
		} else {
			if not fn_borrow.is_empty() {
				append_indexed_diags(fi, fn_borrow, borrow_diags)
			}
			if not fn_move.is_empty() {
				append_indexed_diags(fi, fn_move, move_diags)
			}
		}

		fi += stride
	}

	return OwnBatchResult(
		indices: indices, funcs: funcs, borrow_diags: borrow_diags,
		move_diags: move_diags, abs_borrow_diags: abs_borrow_diags,
		abs_move_diags: abs_move_diags
	)
}

fn merge_own_batch(
	var batch &OwnBatchResult, var funcs &List[FnOwnFacts], var borrow_diags,
	move_diags, abs_borrow_diags, abs_move_diags &List[IndexedDiag]
) Void {
	for k in 0..batch.indices.length().to_int_wrapping() {
		fi := batch.indices[k]
		funcs[fi.to_uint64_wrapping()] = batch.funcs.replace(
			k.to_uint64_wrapping(), FnOwnFacts(0, [], [], [])
		)
	}

	if not batch.borrow_diags.is_empty() {
		borrow_diags.extend(batch.borrow_diags)
	}
	if not batch.move_diags.is_empty() {
		move_diags.extend(batch.move_diags)
	}
	if not batch.abs_borrow_diags.is_empty() {
		abs_borrow_diags.extend(batch.abs_borrow_diags)
	}
	if not batch.abs_move_diags.is_empty() {
		abs_move_diags.extend(batch.abs_move_diags)
	}
}

// `tables` are the line tables of the modules, by file; messages that name a position need them.
export fn check_ownership(
	hir &HirModule, tables &List[LineTable] = [], sources &List[String] = [],
	max_workers Int = 1
) OwnResult {
	var diags = List[Diagnostic]()
	var cloned = hir.tags.map(t => false)
	for node in hir.cloned_nodes {
		cloned[node.to_int().to_uint64_wrapping()] = true
	}

	var fn_names = Set[String]()
	for f in hir.funcs {
		fn_names.add(f.name.clone())
	}

	var resources = hir.structs.map(st => fn_names.contains(f"{st.name}__close"))
	var closures = Map[UInt32, UInt32]()
	for i in 0..hir.tags.length().to_int_wrapping() {
		if hir.tags[i] == HK_CLOSURE {
			closures[hir.a[i]] = i.to_uint32() or 0
		}
	}

	var cf = ClosureFacts()
	captured_vars_by_fn := collect_captured_vars(hir)
	parks := parking_funcs(hir)
	fn_takes := taken_fn_params(hir)
	flow_ctx := flow_context_new(hir, cloned, fn_takes)
	var closure_indices = List[Int]()

	if not closures.is_empty() {
		for fi in 0..hir.funcs.length().to_int_wrapping() {
			f := hir.funcs[fi]
			if not closures.contains(f.id) { continue }
			if (
				f.is_extern or f.body == HIR_NONE
				or (f.local_types.is_empty() and not f.param_types.is_empty())
			) {
				continue
			}

			closure_indices.append(fi)
		}
	}

	if not closure_indices.is_empty() {
		for _pass in 0..(closure_indices.length() + 1) {
			var any_changed = false

			for fi in closure_indices {
				f := hir.funcs[fi]
				flow := build_with_context(hir, f, flow_ctx, cf.mutates, closures[f.id])
				changed := captures_changed(flow)
				prev := cf.mutates.get(f.id)
				if (
					(prev == null and not changed.is_empty())
					or (prev != null and not u32_list_eq(prev, changed))
				) {
					any_changed = true
				}
				cf.mutates[f.id] = changed
				cf.calls_env[f.id] = captures_called(hir, flow)
				cf.changes[f.id] = capture_changes(flow)
			}

			if not any_changed { break }
		}
	}

	n_funcs := hir.funcs.length()
	var workers = max_workers
	if workers < 1 { workers = 1 }
	if workers > OWN_MAX_WORKERS { workers = OWN_MAX_WORKERS }

	worker_cap := n_funcs / 16
	if workers > worker_cap.to_int_wrapping() { workers = worker_cap.to_int_wrapping() }

	var funcs = List[FnOwnFacts]()
	var all_borrow_diags = List[Diagnostic]()
	var all_move_diags = List[Diagnostic]()
	var abs_borrow_diags = List[Diagnostic]()
	var abs_move_diags = List[Diagnostic]()

	if workers <= 1 or n_funcs.to_int_wrapping() < OWN_MIN_PARALLEL {
		for f in hir.funcs {
			var fn_borrow = List[Diagnostic]()
			var fn_move = List[Diagnostic]()
			funcs.append(check_func_ownership(
				hir, f, fn_borrow, fn_move, tables, sources, flow_ctx.cloned, closures,
				resources, cf, captured_vars_by_fn.get(f.id) or Set[UInt32](), parks,
				flow_ctx
			))
			if fn_move.length() > 1 {
				fn_move.sort(
					(a, b) => if a.span.file != b.span.file {
						a.span.file.to_int() - b.span.file.to_int()
					} else {
						a.span.start.to_int() - b.span.start.to_int()
					}
				)
			}

			if f.is_abstract {
				abs_borrow_diags.append_all(fn_borrow)
				abs_move_diags.append_all(fn_move)
			} else {
				all_borrow_diags.append_all(fn_borrow)
				all_move_diags.append_all(fn_move)
			}
		}
	} else {
		var tasks = List[Promise[OwnBatchResult]]()

		// Spawn `workers - 1` background batches and run batch 0 directly on the
		// calling thread without cloning shared state.
		for w in 1..workers {
			hir_c := hir.clone()
			tables_c := tables.clone()
			sources_c := sources.clone()
			closures_c := closures.clone()
			resources_c := resources.clone()
			cf_c := cf.clone()
			cap_c := captured_vars_by_fn.clone()
			parks_c := parks.clone()
			fctx_c := flow_ctx.clone()
			stride := workers
			start := w
			tasks.append(promise(
				() => ok(check_own_batch(
					hir_c, tables_c, sources_c, closures_c, resources_c, cf_c, cap_c,
					parks_c, fctx_c, start, stride
				))
			))
		}

		var local_done = check_own_batch(
			hir, tables, sources, closures, resources, cf, captured_vars_by_fn, parks,
			flow_ctx, 0, workers
		)
		funcs = (0..n_funcs).map(i => FnOwnFacts(i.to_uint32() or 0, [], [], []))

		var idx_borrow = List[IndexedDiag]()
		var idx_move = List[IndexedDiag]()
		var idx_abs_borrow = List[IndexedDiag]()
		var idx_abs_move = List[IndexedDiag]()
		merge_own_batch(
			local_done, funcs, idx_borrow, idx_move, idx_abs_borrow, idx_abs_move
		)

		for wi in 0..tasks.length().to_int_wrapping() {
			waited := tasks[wi].wait()
			var batch_done = if waited.is_ok() {
				waited.get()
			} else {
				check_own_batch(
					hir, tables, sources, closures, resources, cf, captured_vars_by_fn,
					parks, flow_ctx, wi + 1, workers
				)
			}
			merge_own_batch(
				batch_done, funcs, idx_borrow, idx_move, idx_abs_borrow, idx_abs_move
			)
		}

		sort_and_collect_diags(idx_borrow, all_borrow_diags)
		sort_and_collect_diags(idx_move, all_move_diags)
		sort_and_collect_diags(idx_abs_borrow, abs_borrow_diags)
		sort_and_collect_diags(idx_abs_move, abs_move_diags)
	}

	if not abs_borrow_diags.is_empty() or not abs_move_diags.is_empty() {
		var abs_keys = Set[String]()
		for dg in abs_borrow_diags {
			abs_keys.add(f"{dg.span.file}:{dg.span.start}")
		}
		for dg in abs_move_diags {
			abs_keys.add(f"{dg.span.file}:{dg.span.start}")
		}
		all_borrow_diags = all_borrow_diags.filter(
			dg => not abs_keys.contains(f"{dg.span.file}:{dg.span.start}")
		)
		all_move_diags = all_move_diags.filter(
			dg => not abs_keys.contains(f"{dg.span.file}:{dg.span.start}")
		)
		all_borrow_diags.append_all(abs_borrow_diags)
		all_move_diags.append_all(abs_move_diags)
	}

	diags.append_all(all_borrow_diags)
	diags.append_all(all_move_diags)
	return OwnResult(funcs: funcs, diags: diags, parks: parks)
}
