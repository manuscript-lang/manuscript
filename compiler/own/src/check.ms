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
	HK_OR,
	HK_RETURN,
	HK_SUB_CHECKED,
	HK_WHILE,
	HirFunc,
	HirModule from "@hir/hir.ms",
	Diagnostic from "@syntax/span.ms",
)

type OwnChecker {
	hir HirModule
	func HirFunc
	state List[UInt8]
	exit_drops List[DropSite]
	overwrite_drops List[DropSite]
	needs_drop_flag List[Bool]
	diags List[Diagnostic]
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

fn var OwnChecker.use_local(node, local_id UInt32, is_move Bool) Void {
	idx := local_id.to_int()
	if idx >= self.state.length() { return }

	ty := self.func.local_types[idx]
	if is_copy_type(ty) { return }

	st := self.state[idx]
	name := self.func.local_names[idx]

	if st == OWN_MOVED {
		self.err(
			node,
			f"`{name}` was already moved; use `{name}.clone()` if you still need it",
		)
		return
	}

	if st == OWN_MAYBE_MOVED {
		self.err(
			node,
			f"`{name}` may have been moved on another branch; use `{name}.clone()`",
		)
		return
	}

	if is_move {
		self.state[idx] = OWN_MOVED
	}
}

fn var OwnChecker.check_expr(id UInt32, move_target Bool) Void {
	if id == HIR_NONE { return }

	tag := self.hir.tag(id)

	if tag == HK_LOCAL_GET {
		self.use_local(id, self.hir.lhs(id), move_target)
		return
	}

	if tag == HK_NEG_CHECKED or tag == HK_NOT {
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
		for i in 0..ac {
			// Function arguments default to borrow unless explicitly moved;
			// Stage 2 will inspect parameter modes (`move` vs borrow).
			self.check_expr(self.hir.extra[ex + 1 + i], false)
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
		self.check_expr(self.hir.rhs(id), true)
		self.state[lid.to_int()] = OWN_LIVE
		return
	}

	if tag == HK_LOCAL_SET {
		lid := self.hir.lhs(id)
		idx := lid.to_int()
		self.check_expr(self.hir.rhs(id), true)

		if not is_copy_type(self.func.local_types[idx]) {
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
				name := self.func.local_names[i]
				self.err(
					id,
					f"`{name}` is moved inside loop body and would be unavailable on the next iteration",
				)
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
) FnOwnFacts {
	if func.is_extern or func.body == HIR_NONE {
		return FnOwnFacts(func.id, [], [], [])
	}

	var state = func.local_types.map(t => OWN_UNINIT)
	var flags = func.local_types.map(t => false)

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
	)
	checker.check_block(checker.func.body)

	// Elaborate scope-exit drops for every still-live or maybe-moved owned local.
	for i in 0..checker.state.length() {
		if is_copy_type(checker.func.local_types[i]) { continue }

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

export fn check_ownership(hir HirModule) OwnResult {
	var funcs = List[FnOwnFacts]()
	var diags = List[Diagnostic]()
	for f in hir.funcs {
		funcs.append(check_func_ownership(hir.clone(), f.clone(), diags))
	}
	return OwnResult(funcs: funcs, diags: diags)
}
