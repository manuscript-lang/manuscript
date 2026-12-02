// CFG-style forward ownership dataflow and drop elaboration over canonical HIR.
// Enforces Manuscript's one-owner model (use-after-move, loop-carried move,
// branch-conditional drop flags, and overwrite drops on `var` reassignment).
import (
	DropSite,
	FnOwnFacts,
	OWN_LIVE,
	OWN_MAYBE_MOVED,
	OWN_MOVED,
	OWN_UNINIT,
	OwnResult,
	is_copy_type,
	join_state from "./facts.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BLOCK,
	HK_CALL,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_DIV_CHECKED,
	HK_EXPR_STMT,
	HK_IF,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_NULLABLE_OR,
	HK_OR,
	HK_PRINT,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_SUB_CHECKED,
	HK_WHILE,
	HirFunc,
	HirModule from "@hir/hir.ms",
	is_fn_ty from "@hir/types.ms",
	LineTable from "@syntax/diag.ms",
	Diagnostic from "@syntax/span.ms",
)

// A moved value that is used again; `used` is the later use, or HIR_NONE for the next
// iteration of a loop.
type Again {
	local Int
	moved, used UInt32
}

type OwnChecker {
	hir HirModule
	func HirFunc
	state List[UInt8]
	exit_drops List[DropSite]
	overwrite_drops List[DropSite]
	needs_drop_flag List[Bool]
	diags List[Diagnostic]
	// The node that last moved each local, and the line tables of the modules (by
	// file).
	moved_at List[UInt32]
	again List[Again]
	// Parameters the caller keeps: borrowed, not `var`. Handing one on as an owner is
	// an error.
	views List[Bool]
	// The local that owns the value each local names: itself, or the owner it views.
	root List[Int]
	unreachable Bool = false
}

fn var OwnChecker.err(node UInt32, move msg String) Void {
	self.diags.append(
		Diagnostic(
			phase: "ownership",
			span: self.hir.span(node).clone(),
			message: msg,
		)
	)
}

// `line:column` of `node`, or empty when the module's line table is not at hand.
fn where(hir HirModule, tables List[LineTable], node UInt32) String {
	span := hir.span(node)
	file := span.file.to_int()
	if file >= tables.length() { return "" }

	at := tables[file].line_col(span.start)
	return f"{at.line}:{at.column}"
}

// Reports, at each move, where the moved value is used again.
fn var OwnChecker.report_again(tables List[LineTable]) Void {
	for a in self.again {
		name := self.func.local_names[a.local]
		pos := if a.used == HIR_NONE { "" } else { where(self.hir, tables, a.used) }
		later := if a.used == HIR_NONE {
			" on the next loop iteration"
		} else if pos.is_empty() {
			""
		} else {
			f" at {pos}"
		}
		self.diags.append(
			Diagnostic(
				phase: "ownership",
				span: self.hir.span(a.moved).clone(),
				message: f"`{name}` is moved here but used again{later}; a value has one owner, so move it only at its last use, or pass `{name}.clone()` if the original is still needed",
			)
		)
	}
}

fn var OwnChecker.use_local(node, local_id UInt32, is_move Bool) Void {
	if local_id.to_int() >= self.state.length() { return }

	idx := self.root[local_id.to_int()]
	ty := self.func.local_types[idx]
	if is_copy_type(ty) { return }

	st := self.state[idx]

	if st == OWN_MOVED or st == OWN_MAYBE_MOVED {
		self.again.append(Again(idx, self.moved_at[idx], node))
		self.state[idx] = OWN_LIVE
		return
	}

	if is_move and self.views[idx] {
		name := self.func.local_names[idx]
		self.err(
			node,
			f"`{name}` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `{name}.clone()`",
		)
		return
	}

	if is_move {
		self.state[idx] = OWN_MOVED
		self.moved_at[idx] = node
	}
}

// A binding from a bare name views that value instead of taking it: `lid` names what
// `rhs` names. Returns false when `rhs` is anything else.
fn var OwnChecker.bind_view(lid, rhs UInt32) Bool {
	if rhs == HIR_NONE or self.hir.tag(
		rhs
	) != HK_LOCAL_GET { return false }
	if is_copy_type(self.func.local_types[lid.to_int()]) { return false }

	self.use_local(rhs, self.hir.lhs(rhs), false)
	self.root[lid.to_int()] = self.root[self.hir.lhs(rhs).to_int()]
	self.state[lid.to_int()] = OWN_LIVE
	return true
}

fn var OwnChecker.check_expr(id UInt32, move_target Bool) Void {
	if id == HIR_NONE { return }

	tag := self.hir.tag(id)

	if tag == HK_LOCAL_GET {
		self.use_local(id, self.hir.lhs(id), move_target)
		return
	}

	if tag == HK_NULLABLE_OR {
		// `x or d` takes the payload of `x`, unless the payload is a scalar.
		self.check_expr(self.hir.lhs(id), not is_copy_type(self.hir.ty(id)))
		self.check_expr(self.hir.rhs(id), false)
		return
	}

	if tag == HK_STRUCT_INIT {
		// Each field takes its argument.
		ex := self.hir.rhs(id).to_int()
		for i in 0..self.hir.extra[ex].to_int() {
			self.check_expr(self.hir.extra[ex + 1 + i], true)
		}
		return
	}

	if tag == HK_NEG_CHECKED or tag == HK_NOT or tag == HK_PRINT {
		self.check_expr(self.hir.lhs(id), false)
		return
	}

	if (
		tag == HK_ADD_CHECKED
		or tag == HK_SUB_CHECKED
		or tag == HK_MUL_CHECKED
		or tag == HK_DIV_CHECKED
		or tag == HK_MOD_CHECKED
		or tag == HK_CMP_EQ
		or tag == HK_CMP_NE
		or tag == HK_CMP_LT
		or tag == HK_CMP_LE
		or tag == HK_CMP_GT
		or tag == HK_CMP_GE
		or tag == HK_AND
		or tag == HK_OR
	) {
		self.check_expr(self.hir.lhs(id), false)
		self.check_expr(self.hir.rhs(id), false)
		return
	}

	if tag == HK_CALL {
		ex := self.hir.rhs(id).to_int()
		ac := self.hir.extra[ex].to_int()
		callee := self.hir.lhs(id).to_int()
		modes := if callee < self.hir.funcs.length() {
			self.hir.funcs[callee].param_modes.clone()
		} else {
			List[UInt32]()
		}

		for i in 0..ac {
			// An argument is borrowed unless its parameter is declared `move`.
			takes := i < modes.length() and modes[i] == 1
			self.check_expr(self.hir.extra[ex + 1 + i], takes)
		}

		return
	}

	if tag == HK_IF {
		self.check_expr(self.hir.lhs(id), false)

		ex := self.hir.rhs(id).to_int()
		then_id := self.hir.extra[ex]
		else_id := self.hir.extra[ex + 1]
		before := self.state.clone()
		before_u := self.unreachable
		self.check_stmt(then_id)

		after_then := self.state.clone()
		then_u := self.unreachable
		self.state = before
		self.unreachable = before_u
		if else_id != HIR_NONE {
			self.check_stmt(else_id)
		}

		else_u := self.unreachable

		if then_u and else_u {
			self.unreachable = true
		} else if then_u {
			self.unreachable = false
		} else if else_u {
			self.state = after_then
			self.unreachable = false
		} else {
			for i in 0..self.state.length() {
				joined := join_state(after_then[i], self.state[i])
				self.state[i] = joined
				if joined == OWN_MAYBE_MOVED {
					self.needs_drop_flag[i] = true
				}
			}
		}

		return
	}

	if tag == HK_BLOCK {
		self.check_block(id)
	}
}

fn var OwnChecker.check_block(block_id UInt32) Void {
	if block_id == HIR_NONE { return }

	ex := self.hir.lhs(block_id).to_int()
	count := self.hir.rhs(block_id).to_int()
	for i in 0..count {
		self.check_stmt(self.hir.extra[ex + i])
	}
}

fn var OwnChecker.check_stmt(id UInt32) Void {
	if id == HIR_NONE { return }

	tag := self.hir.tag(id)

	if tag == HK_BLOCK {
		self.check_block(id)
		return
	}

	if tag == HK_LOCAL_DEF {
		lid := self.hir.lhs(id)
		if self.bind_view(lid, self.hir.rhs(id)) { return }

		self.check_expr(self.hir.rhs(id), true)
		self.root[lid.to_int()] = lid.to_int()
		self.state[lid.to_int()] = OWN_LIVE
		return
	}

	if tag == HK_LOCAL_SET {
		lid := self.hir.lhs(id)
		idx := lid.to_int()
		viewed := (
			self.hir.rhs(id) != HIR_NONE
			and self.hir.tag(self.hir.rhs(id)) == HK_LOCAL_GET
		)
		if not viewed { self.check_expr(self.hir.rhs(id), true) }

		if not is_copy_type(self.func.local_types[idx]) and self.root[idx] == idx {
			st := self.state[idx]
			if st == OWN_LIVE or st == OWN_MAYBE_MOVED {
				self.overwrite_drops.append(
					DropSite(
						hir_node: id,
						local_id: lid,
						conditional: st == OWN_MAYBE_MOVED,
					)
				)
			}
		}

		if viewed and self.bind_view(
			lid,
			self.hir.rhs(id),
		) { return }

		self.root[idx] = idx
		self.state[idx] = OWN_LIVE
		return
	}

	if tag == HK_RETURN {
		self.check_expr(self.hir.lhs(id), true)
		self.unreachable = true
		return
	}

	if tag == HK_WHILE {
		self.check_expr(self.hir.lhs(id), false)

		before := self.state.clone()
		self.check_block(self.hir.rhs(id))

		// Back-edge check: any non-copy local live before the loop that was moved
		// in the body without being re-initialized would fail on the next iteration.
		for i in 0..self.state.length() {
			if is_copy_type(self.func.local_types[i]) { continue }

			if before[i] == OWN_LIVE and self.state[i] != OWN_LIVE {
				self.again.append(Again(i, self.moved_at[i], HIR_NONE))
				self.needs_drop_flag[i] = true
			}

			joined := join_state(before[i], self.state[i])
			self.state[i] = joined
			if joined == OWN_MAYBE_MOVED { self.needs_drop_flag[i] = true }
		}

		return
	}

	if tag == HK_EXPR_STMT {
		self.check_expr(self.hir.lhs(id), false)
		return
	}

	self.check_expr(id, false)
}

fn check_func_ownership(
	move hir HirModule,
	move func HirFunc,
	var diags List[Diagnostic],
	tables List[LineTable],
) FnOwnFacts {
	if func.is_extern or func.body == HIR_NONE {
		return FnOwnFacts(func.id, [], [], [])
	}

	var state = func.local_types.map(t => OWN_UNINIT)
	var flags = func.local_types.map(t => false)
	var moved_at = func.local_types.map(t => HIR_NONE)
	var views = func.local_types.map(t => false)
	var root = func.local_types.map(t => 0)
	for i in 0..root.length() {
		root[i] = i
	}

	for i in 0..func.param_names.length() {
		is_var := i < func.param_is_var.length() and func.param_is_var[i]
		mode := if i < func.param_modes.length() { func.param_modes[i] } else { 0 }
		views[i] = (
			not func.param_modes.is_empty()
			and not is_var
			and mode == 0
			and not is_fn_ty(func.param_types[i])
		)
	}

	// Parameters start live at function entry.
	for i in 0..func.param_names.length() {
		state[i] = OWN_LIVE
	}

	var checker = OwnChecker(
		hir: hir,
		func: func,
		state: state,
		exit_drops: List[DropSite](),
		overwrite_drops: List[DropSite](),
		needs_drop_flag: flags,
		diags: List[Diagnostic](),
		moved_at: moved_at,
		again: List[Again](),
		views: views,
		root: root,
	)
	checker.check_block(checker.func.body)
	checker.report_again(tables)

	// Elaborate scope-exit drops for every still-live or maybe-moved owned local.
	for i in 0..checker.state.length() {
		if is_copy_type(checker.func.local_types[i]) or checker.root[i] != i { continue }

		st := checker.state[i]
		if st == OWN_LIVE or st == OWN_MAYBE_MOVED {
			checker.exit_drops.append(
				DropSite(
					hir_node: checker.func.body,
					local_id: i.to_uint32() or 0,
					conditional: st == OWN_MAYBE_MOVED or checker.needs_drop_flag[
						i
					],
				)
			)
		}
	}

	diags.extend(checker.diags)
	return FnOwnFacts(
		fn_id: checker.func.id,
		exit_drops: checker.exit_drops.clone(),
		overwrite_drops: checker.overwrite_drops.clone(),
		needs_drop_flag: checker.needs_drop_flag.clone(),
	)
}

// `tables` are the line tables of the modules, by file; messages that name a position need them.
export fn check_ownership(hir HirModule, tables List[LineTable] = []) OwnResult {
	var funcs = List[FnOwnFacts]()
	var diags = List[Diagnostic]()
	for f in hir.funcs {
		funcs.append(check_func_ownership(hir.clone(), f.clone(), diags, tables))
	}
	return OwnResult(funcs: funcs, diags: diags)
}
