// Pass 2: parallel per-module semantic & body checking over immutable WorkspaceIndex.
import (
	Promise, promise from "@std/concurrency/promise.ms",

	ModuleSymbols, WorkspaceIndex, build_workspace_index from "./index.ms",
	AST_NONE,
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BLOCK,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_CONTINUE,
	NK_ENUM_DECL,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_FOR,
	NK_IF,
	NK_INDEX,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_RANGE,
	NK_RETURN,
	NK_TEST_DECL,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_TYPE_DECL,
	NK_UNARY,
	NK_VAR,
	NK_WHILE from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
)

export type WorkspaceReport {
	module_count, fn_count, type_count Int
	index WorkspaceIndex
	diags List[String]
}

type ModuleCheckOut {
	fn_count, type_count Int
	diags List[String]
}

type BodyChecker {
	path String
	ast Ast
	syms ModuleSymbols
	scopes List[Map[String, Bool]]
	loop_depth Int
	diags List[String]
}

fn var BodyChecker.push_scope() Void {
	self.scopes.append(Map[String, Bool]())
}

fn var BodyChecker.pop_scope() Void {
	if self.scopes.length() > 1 {
		void self.scopes.pop()
	}
}

fn var BodyChecker.define(name String, is_mut Bool) Void {
	top := self.scopes.length().to_int_wrapping() - 1
	self.scopes[top].add(name, is_mut)
}

fn BodyChecker.lookup_mut(name &String) Bool? {
	var i = self.scopes.length().to_int_wrapping() - 1

	while i >= 0 {
		found := self.scopes[i].get(name)
		if found != null { return found }

		i -= 1
	}

	return null
}

fn var BodyChecker.error(node UInt32, msg &String) Void {
	sp := self.ast.span(node)
	self.diags.append(f"{self.path}:{sp.start}: {msg}")
}

fn var BodyChecker.check_block(block_id UInt32) Void {
	if block_id == AST_NONE { return }

	self.push_scope()

	ex := self.ast.lhs(block_id).to_int()
	count := self.ast.rhs(block_id).to_int()
	for i in 0..count {
		self.check_stmt(self.ast.extra[ex + i])
	}
	self.pop_scope()
}

fn var BodyChecker.check_stmt(id UInt32) Void {
	if id == AST_NONE { return }

	tag := self.ast.tag(id)

	if tag == NK_BLOCK {
		self.check_block(id)
	} else if tag == NK_LET {
		self.check_expr(self.ast.rhs(id))

		name_id := self.ast.lhs(id)
		if name_id != 0 {
			self.define(self.ast.strings.get(name_id).clone(), false)
		}
	} else if tag == NK_VAR {
		self.check_expr(self.ast.rhs(id))

		name_id := self.ast.lhs(id)
		if name_id != 0 {
			self.define(self.ast.strings.get(name_id).clone(), true)
		}
	} else if tag == NK_TYPED_BIND {
		ex := self.ast.rhs(id).to_int()
		is_mut := self.ast.extra[ex] != 0
		self.check_expr(self.ast.extra[ex + 2])

		name_id := self.ast.lhs(id)
		if name_id != 0 {
			self.define(self.ast.strings.get(name_id).clone(), is_mut)
		}
	} else if tag == NK_ASSIGN {
		name := self.ast.strings.get(self.ast.lhs(id)).clone()
		self.check_expr(self.ast.rhs(id))

		m := self.lookup_mut(name)
		if m != null and not m {
			self.error(id, f"cannot assign to immutable binding `{name}`")
		}
	} else if tag == NK_ASSIGN_TARGET {
		self.check_expr(self.ast.lhs(id))
		self.check_expr(self.ast.rhs(id))
	} else if tag == NK_RETURN {
		self.check_expr(self.ast.lhs(id))
	} else if tag == NK_BREAK {
		if self.loop_depth == 0 {
			self.error(id, "`break` outside of loop")
		}
	} else if tag == NK_CONTINUE {
		if self.loop_depth == 0 {
			self.error(id, "`continue` outside of loop")
		}
	} else if tag == NK_WHILE {
		self.check_expr(self.ast.lhs(id))
		self.loop_depth += 1
		self.check_block(self.ast.rhs(id))
		self.loop_depth -= 1
	} else if tag == NK_FOR {
		ex := self.ast.rhs(id).to_int()
		self.check_expr(self.ast.extra[ex])
		self.push_scope()

		name_id := self.ast.lhs(id)
		if name_id != 0 {
			self.define(self.ast.strings.get(name_id).clone(), false)
		}
		self.loop_depth += 1
		self.check_block(self.ast.extra[ex + 1])
		self.loop_depth -= 1
		self.pop_scope()
	} else if tag == NK_FN_DECL {
		self.check_fn(id)
	} else if tag == NK_EXPR_STMT {
		self.check_expr(self.ast.lhs(id))
	} else {
		self.check_expr(id)
	}
}

fn var BodyChecker.check_expr(id UInt32) Void {
	if id == AST_NONE { return }

	tag := self.ast.tag(id)

	if tag == NK_UNARY {
		self.check_expr(self.ast.rhs(id))
	} else if tag == NK_BINARY {
		ex := self.ast.rhs(id).to_int()
		self.check_expr(self.ast.extra[ex])
		self.check_expr(self.ast.extra[ex + 1])
	} else if tag == NK_IF {
		self.check_expr(self.ast.lhs(id))

		ex := self.ast.rhs(id).to_int()
		self.check_stmt(self.ast.extra[ex])
		self.check_stmt(self.ast.extra[ex + 1])
	} else if tag == NK_CALL or tag == NK_CALL_EXPR {
		if tag == NK_CALL_EXPR {
			self.check_expr(self.ast.lhs(id))
		}

		ex := self.ast.rhs(id).to_int()
		ac := self.ast.extra[ex].to_int()
		for i in 0..ac {
			self.check_expr(self.ast.extra[ex + 1 + i])
		}
	} else if tag == NK_MEMBER or tag == NK_TRY or tag == NK_TYPE_APPLY {
		self.check_expr(self.ast.lhs(id))
	} else if tag == NK_INDEX or tag == NK_RANGE {
		self.check_expr(self.ast.lhs(id))
		self.check_expr(self.ast.rhs(id))
	} else if tag == NK_LIST_LIT {
		ex := self.ast.lhs(id).to_int()
		cnt := self.ast.rhs(id).to_int()
		for i in 0..cnt {
			self.check_expr(self.ast.extra[ex + i])
		}
	} else if tag == NK_MAP_LIT {
		ex := self.ast.lhs(id).to_int()
		pairs := self.ast.rhs(id).to_int()
		for i in 0..(pairs * 2) {
			self.check_expr(self.ast.extra[ex + i])
		}
	} else if tag == NK_MATCH {
		self.check_expr(self.ast.lhs(id))

		ex := self.ast.rhs(id).to_int()
		arms := self.ast.extra[ex].to_int()

		for i in 0..arms {
			self.push_scope()
			self.check_stmt(self.ast.extra[ex + 1 + i * 2 + 1])
			self.pop_scope()
		}
	} else if tag == NK_LAMBDA {
		ex := self.ast.lhs(id).to_int()
		pc := self.ast.extra[ex].to_int()
		self.push_scope()
		for i in 0..pc {
			self.define(self.ast.strings.get(self.ast.extra[ex + 1 + i]).clone(), false)
		}
		self.check_stmt(self.ast.rhs(id))
		self.pop_scope()
	} else if tag == NK_NAMED_ARG {
		self.check_expr(self.ast.rhs(id))
	} else if tag == NK_BLOCK {
		self.check_block(id)
	}
}

fn var BodyChecker.check_fn(decl UInt32) Void {
	ex := self.ast.rhs(decl).to_int()
	pc := self.ast.extra[ex + 2].to_int()
	body := self.ast.extra[ex + 3 + pc * 2]
	if body == AST_NONE { return }

	self.push_scope()

	var seen = Map[String, Bool]()

	for i in 0..pc {
		pname := self.ast.strings.get(self.ast.extra[ex + 3 + i * 2]).clone()
		if seen.get(pname) != null {
			self.error(decl, f"duplicate parameter `{pname}`")
		}
		seen.add(pname.clone(), true)
		self.define(pname, true)
	}

	self.check_block(body)
	self.pop_scope()
}

fn check_module_worker(mod Module, syms ModuleSymbols) ModuleCheckOut! {
	var checker = BodyChecker(
		path: mod.path.clone(), ast: mod.ast, syms: syms, scopes: [Map[String, Bool]()],
		loop_depth: 0, diags: List[String]()
	)
	var fn_count = 0
	var type_count = 0
	decls := checker.ast.decls.clone()

	for d in decls {
		tag := checker.ast.tag(d)

		if tag == NK_FN_DECL {
			fn_count += 1
			checker.check_fn(d)
		} else if tag == NK_TYPE_DECL {
			type_count += 1

			ex := checker.ast.rhs(d).to_int()
			fc := checker.ast.extra[ex + 1].to_int()
			var seen = Map[String, Bool]()

			for i in 0..fc {
				fname := checker.ast.strings.get(
					checker.ast.extra[ex + 2 + i * 3]
				).clone()
				if seen.get(fname) != null {
					checker.error(d, f"duplicate field `{fname}`")
				}
				seen.add(fname, true)
			}
		} else if tag == NK_ENUM_DECL {
			type_count += 1
		} else if tag == NK_CONST_DECL {
			ex := checker.ast.rhs(d).to_int()
			checker.check_expr(checker.ast.extra[ex + 2])
		} else if tag == NK_TEST_DECL {
			checker.check_block(checker.ast.rhs(d))
		}
	}

	return ok(ModuleCheckOut(
		fn_count: fn_count, type_count: type_count, diags: checker.diags.clone()
	))
}

export fn check_workspace(graph &ProjectGraph) WorkspaceReport! {
	index := build_workspace_index(graph)
	var diags = graph.diags.clone()
	diags.extend(index.diags)

	var tasks = List[Promise[ModuleCheckOut]]()

	for i in 0..graph.modules.length().to_int_wrapping() {
		mod := graph.modules[i].clone()
		syms := index.modules[i].clone()
		tasks.append(promise(() => check_module_worker(mod.clone(), syms.clone())))
	}

	var fn_count = 0
	var type_count = 0

	for task in tasks {
		out := task.wait()?
		fn_count += out.fn_count
		type_count += out.type_count
		diags.extend(out.diags)
	}

	return ok(WorkspaceReport(
		module_count: graph.modules.length().to_int_wrapping(), fn_count: fn_count,
		type_count: type_count, index: index, diags: diags
	))
}
