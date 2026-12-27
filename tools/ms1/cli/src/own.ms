// Ownership, borrow, mutation, and deterministic drop-schedule analysis.
import (
	Decl, Expr, Stmt from "./ast.ms",
	CheckedProgram from "./check.ms",
	DiagBag, Span from "./diag.ms",
	LoadedProgram from "./project.ms",
)

export type OwnSlot {
	name String
	ty UInt32
	is_var, is_borrowed, owned_heap Bool
	span Span
	moved Bool = false
}

export type DropSchedule {
	// Function name -> list of owned local names that need drops at exit
	fn_drops Map[String, List[String]] = Map[String, List[String]]()
}

type OwnChecker {
	prog &LoadedProgram
	checked &CheckedProgram
	scopes List[Map[String, OwnSlot]] = []
	drops DropSchedule = DropSchedule()
	diags DiagBag = DiagBag()
}

fn var OwnChecker.push_scope() Void {
	self.scopes.append(Map[String, OwnSlot]())
}

fn var OwnChecker.pop_scope() List[String] {
	var to_drop = List[String]()
	if self.scopes.is_empty() { return to_drop }

	top := self.scopes.pop()
	if top != null {
		for e in top.entries() {
			if e.value.owned_heap and not e.value.moved and not e.value.is_borrowed {
				to_drop.append(e.key.clone())
			}
		}
	}
	return to_drop
}

fn var OwnChecker.define(slot OwnSlot) Void {
	if self.scopes.is_empty() { self.push_scope() }
	self.scopes[self.scopes.length() - 1].add(slot.name.clone(), slot)
}

fn OwnChecker.lookup(name &String) OwnSlot? {
	var i = self.scopes.length()

	while i > 0 {
		i -= 1

		found := self.scopes[i].get(name)
		if found != null { return found.clone() }
	}

	return null
}

fn var OwnChecker.mark_moved(name &String) Void {
	var i = self.scopes.length()

	while i > 0 {
		i -= 1

		slot := self.scopes[i].get(name)

		if slot != null {
			var upd = slot.clone()
			upd.moved = true
			self.scopes[i].add(name.clone(), upd)
			return
		}
	}
}

export fn check_ownership(
	prog &LoadedProgram, checked &CheckedProgram, var diags &DiagBag
) DropSchedule {
	var oc = OwnChecker(prog: prog, checked: checked)

	for mod_id in prog.order {
		m := prog.modules[mod_id.to_uint64()]
		for d in m.decls {
			oc.check_decl(d)
		}
	}

	diags.items.extend(oc.diags.items)
	return oc.drops
}

fn var OwnChecker.check_decl(d &Decl) Void {
	match d.kind {
		Fn(name, recv, _, rvar, _, _, _, params, _, body, _, is_ext) => {
			if is_ext or body.is_empty() { return }

			self.push_scope()
			if not recv.is_empty() {
				self.define(OwnSlot(
					name: "self", ty: 0, is_var: rvar, is_borrowed: true,
					owned_heap: false, span: d.span.clone()
				))
			}
			for p in params {
				self.define(OwnSlot(
					name: p.name.clone(), ty: 0, is_var: p.is_var,
					is_borrowed: not p.is_own, owned_heap: p.is_own,
					span: p.span.clone()
				))
			}
			self.check_stmts(body)

			fn_key := if recv.is_empty() { name.clone() } else { f"{recv}.{name}" }
			self.drops.fn_drops.add(fn_key, self.pop_scope())
		}
		TestDef(name, body) => {
			self.push_scope()
			self.check_stmts(body)
			self.drops.fn_drops.add(f"test::{name}", self.pop_scope())
		}
		_ => void
	}
}

fn var OwnChecker.check_stmts(stmts &List[Stmt]) Void {
	for s in stmts { self.check_stmt(s) }
}

fn var OwnChecker.check_assign_target(target &Expr) Void {
	match target.kind {
		Name(nm) => {
			slot := self.lookup(nm)
			if slot != null and not slot.is_var {
				self.diags.own_err(
					target.span.clone(),
					f"cannot assign to immutable binding '{nm}'; declare it with 'var {nm} = ...'",
				)
			}
		}
		_ => self.check_expr(target)
	}
}

fn var OwnChecker.check_stmt(s &Stmt) Void {
	match s.kind {
		Bind(name, _, value, is_var) => {
			self.check_expr(value)
			if name != "_" {
				self.define(OwnSlot(
					name: name.clone(), ty: 0, is_var: is_var, is_borrowed: false,
					owned_heap: true, span: s.span.clone()
				))
			}
		}
		Destructure(names, value, is_var) => {
			self.check_expr(value)
			for nm in names {
				if nm != "_" {
					self.define(OwnSlot(
						name: nm.clone(), ty: 0, is_var: is_var, is_borrowed: false,
						owned_heap: true, span: s.span.clone()
					))
				}
			}
		}
		Assign(target, _, value) => {
			self.check_expr(value)
			self.check_assign_target(target)
		}
		ExprStmt(e, _) => self.check_expr(e)
		Return(val) => {
			if val != null { self.check_expr(val) }
		}
		IfStmt(cond, bind_name, then_b, else_b) => {
			self.check_expr(cond)
			self.push_scope()
			if not bind_name.is_empty() and bind_name != "_" {
				self.define(OwnSlot(
					name: bind_name.clone(), ty: 0, is_var: false, is_borrowed: false,
					owned_heap: true, span: s.span.clone()
				))
			}
			self.check_stmts(then_b)
			void self.pop_scope()

			if not else_b.is_empty() {
				self.push_scope()
				self.check_stmts(else_b)
				void self.pop_scope()
			}
		}
		WhileStmt(cond, body) => {
			self.check_expr(cond)
			self.push_scope()
			self.check_stmts(body)
			void self.pop_scope()
		}
		ForStmt(v1, v2, iter, body) => {
			self.check_expr(iter)
			self.push_scope()
			if v1 != "_" {
				self.define(OwnSlot(
					name: v1.clone(), ty: 0, is_var: false, is_borrowed: true,
					owned_heap: false, span: s.span.clone()
				))
			}
			if not v2.is_empty() and v2 != "_" {
				self.define(OwnSlot(
					name: v2.clone(), ty: 0, is_var: false, is_borrowed: true,
					owned_heap: false, span: s.span.clone()
				))
			}
			self.check_stmts(body)
			void self.pop_scope()
		}
		BreakStmt | ContinueStmt => void
	}
}

fn var OwnChecker.check_expr(e &Expr) Void {
	match e.kind {
		Name(nm) => {
			slot := self.lookup(nm)
			if slot != null and slot.moved {
				self.diags.own_err(
					e.span.clone(),
					f"use of moved value '{nm}'; call '.clone()' before moving if you still need it",
				)
			}
		}
		Unary(_, op) => self.check_expr(op)
		Binary(_, l, r) | OrElse(l, r) => {
			self.check_expr(l)
			self.check_expr(r)
		}
		Member(o, _) => self.check_expr(o)
		Index(o, i) => {
			self.check_expr(o)
			self.check_expr(i)
		}
		Call(c, _, args) => {
			self.check_expr(c)
			for a in args { self.check_expr(a.value) }
		}
		ListLit(items) => {
			for it in items { self.check_expr(it) }
		}
		MapLit(entries) => {
			for ent in entries {
				self.check_expr(ent.key)
				self.check_expr(ent.val)
			}
		}
		FStr(_, exprs) => {
			for sub in exprs { self.check_expr(sub) }
		}
		IfExpr(cond, _, tb, eb) => {
			self.check_expr(cond)
			self.push_scope()
			self.check_stmts(tb)
			void self.pop_scope()
			self.push_scope()
			self.check_stmts(eb)
			void self.pop_scope()
		}
		MatchExpr(scrut, arms) => {
			self.check_expr(scrut)

			for arm in arms {
				self.push_scope()
				self.check_stmts(arm.body)

				av := arm.value
				if av != null { self.check_expr(av) }
				void self.pop_scope()
			}
		}
		Lambda(_, _, body) => {
			self.push_scope()
			self.check_stmts(body)
			void self.pop_scope()
		}
		_ => void
	}
}
