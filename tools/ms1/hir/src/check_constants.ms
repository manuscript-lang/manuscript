// What a module-level constant may contain, and constant cycles (C:
// `check/constants.c`).
import (
	Checker from "./check_state.ms",
	is_intrinsic_name, is_prelude_type_name from "./resolve_prelude.ms",
	Ast,
	NK_BINARY,
	NK_BOOL_LIT,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FLOAT_LIT,
	NK_FN_DECL,
	NK_FSTR_LIT,
	NK_IDENT,
	NK_IMPORT_DECL,
	NK_INDEX,
	NK_INTERFACE_DECL,
	NK_INT_LIT,
	NK_LAMBDA,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NULL_LIT,
	NK_STR_LIT,
	NK_TYPE_ALIAS,
	NK_TYPE_APPLY,
	NK_TYPE_DECL,
	NK_UNARY,
	NK_VOID_LIT from "@syntax/ast.ms",
)

// How a module-level name is described when a constant refers to it, or empty for a
// constant.
fn describe(tag UInt8) String {
	if tag == NK_FN_DECL { return "a function" }
	if tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL {
		return "a type"
	}
	if tag == NK_TYPE_ALIAS { return "a type" }

	return ""
}

type Walker {
	ast Ast
	// The tag of each declaration of the module, by name.
	kinds Map[String, UInt8]
	// The initialiser of each constant of the module, by name.
	values Map[String, UInt32]
	// The declaration of each constant of the module, by name.
	decls Map[String, UInt32]
	// Type names imported into this module via `import`.
	imported_types Set[String] = Set[String]()
	// 1 while a constant's references are walked, 2 once they are.
	state Map[String, Int] = Map[String, Int]()
	reported Set[String] = Set[String]()
}

fn Walker.reject(var cx &Checker, node UInt32) Void {
	cx.report(
		self.ast.span(node).clone(),
		"MS3070",
		"a constant takes literals, operators, collections, and other constants; compute this value in a function",
	)
}

fn Walker.acceptable_all(var cx &Checker, from, count Int) Bool {
	var every = true
	for i in 0..count {
		if not self.acceptable(cx, self.ast.extra[from + i]) { every = false }
	}
	return every
}

// Whether the constant expression `node` holds only what a constant may; reports the
// first part that is not.
fn Walker.acceptable(var cx &Checker, node UInt32) Bool {
	tag := self.ast.tag(node)
	if (
		tag == NK_INT_LIT or tag == NK_FLOAT_LIT or tag == NK_BOOL_LIT
		or tag == NK_STR_LIT or tag == NK_FSTR_LIT or tag == NK_NULL_LIT
		or tag == NK_VOID_LIT
	) {
		return true
	}
	if tag == NK_UNARY {
		return self.acceptable(cx, self.ast.rhs(node))
	}

	if tag == NK_BINARY {
		ex := self.ast.rhs(node).to_int()
		return (
			self.acceptable(cx, self.ast.extra[ex])
			and self.acceptable(cx, self.ast.extra[ex + 1])
		)
	}

	if tag == NK_LIST_LIT {
		ex := self.ast.lhs(node).to_int()
		count := self.ast.rhs(node).to_int()
		return self.acceptable_all(cx, ex, count)
	}

	if tag == NK_MAP_LIT {
		ex := self.ast.lhs(node).to_int()
		return self.acceptable_all(cx, ex, self.ast.rhs(node).to_int() * 2)
	}

	if tag == NK_MEMBER {
		owner := self.ast.lhs(node)

		if self.ast.tag(owner) == NK_IDENT {
			name := self.ast.strings.get(self.ast.lhs(owner))
			kind := self.kinds.get(name)
			if kind != null and describe(kind) == "a type" { return true }
			if (
				kind == null
				and (
					self.imported_types.contains(name) or is_prelude_type_name(name)
					or is_intrinsic_name(name)
				)
			) {
				return true
			}
		}

		self.reject(cx, node)
		return false
	}

	if tag == NK_IDENT {
		name := self.ast.strings.get(self.ast.lhs(node))
		kind := self.kinds.get(name)
		if kind == null or describe(kind).is_empty() { return true }

		cx.report(
			self.ast.span(node).clone(),
			"MS3000",
			f"a constant can refer only to other constants, but {name} is {describe(kind)}; compute the value in a function",
		)
		return false
	}

	if (
		tag == NK_CALL or tag == NK_CALL_EXPR or tag == NK_INDEX or tag == NK_LAMBDA
		or tag == NK_MATCH or tag == NK_TYPE_APPLY
	) {
		self.reject(cx, node)
		return false
	}

	return true
}

// The constants of the module that the expression `node` names.
fn Walker.references(node UInt32) List[String] {
	tag := self.ast.tag(node)

	if tag == NK_IDENT {
		name := self.ast.strings.get(self.ast.lhs(node)).clone()
		return if self.values.contains(name) { [name] } else { [] }
	}

	if tag == NK_UNARY {
		return self.references(self.ast.rhs(node))
	}

	if tag == NK_BINARY {
		ex := self.ast.rhs(node).to_int()
		var out = self.references(self.ast.extra[ex])
		out.extend(self.references(self.ast.extra[ex + 1]))
		return out
	}

	if tag == NK_MEMBER {
		return self.references(self.ast.lhs(node))
	}

	if tag == NK_LIST_LIT {
		ex := self.ast.lhs(node).to_int()
		return (0..self.ast.rhs(node).to_int()).flat_map(
			i => self.references(self.ast.extra[ex + i])
		)
	}

	if tag == NK_MAP_LIT {
		ex := self.ast.lhs(node).to_int()
		return (0..self.ast.rhs(node).to_int() * 2).flat_map(
			i => self.references(self.ast.extra[ex + i])
		)
	}

	return []
}

fn var Walker.visit(var cx &Checker, name &String) Void {
	if self.state.get(name) == 1 {
		if self.reported.contains(name) { return }

		self.reported.add(name.clone())

		decl := self.decls.get(name) or 0
		cx.report(
			self.ast.span(decl).clone(),
			"MS3000",
			f"constant {name} depends on itself; break the cycle or compute the value in a function",
		)
		return
	}

	if self.state.get(name) == 2 { return }

	self.state[name.clone()] = 1
	for next in self.references(self.values.get(name) or 0) {
		self.visit(cx, next)
	}
	self.state[name.clone()] = 2
}

export fn check_constants(var cx &Checker, ast &Ast) Void {
	var walker = Walker(
		ast: ast.clone(), kinds: Map[String, UInt8](), values: Map[String, UInt32](),
		decls: Map[String, UInt32]()
	)

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_IMPORT_DECL {
			ex := ast.lhs(decl).to_int()
			if ex >= ast.extra.length().to_int_wrapping() { continue }

			groups := ast.extra[ex].to_int()
			var cursor = ex + 1

			for _g in 0..groups {
				if cursor + 1 >= ast.extra.length().to_int_wrapping() { break }

				name_count := ast.extra[cursor + 1].to_int()
				cursor += 2

				for _k in 0..name_count {
					if cursor + 1 >= ast.extra.length().to_int_wrapping() { break }

					orig := ast.strings.get(ast.extra[cursor])
					alias := ast.strings.get(ast.extra[cursor + 1])

					if not orig.is_empty() {
						first := orig.view_bytes().get(0)
						if first >= 65 and first <= 90 {
							walker.imported_types.add(alias.clone())
						}
					}

					cursor += 2
				}
			}

			continue
		}

		if ast.lhs(decl) == 0 { continue }
		if tag != NK_CONST_DECL and describe(tag).is_empty() { continue }

		name := ast.strings.get(ast.lhs(decl)).clone()
		walker.kinds[name.clone()] = tag

		if tag == NK_CONST_DECL {
			walker.values[name.clone()] = ast.extra[ast.rhs(decl).to_int() + 2]
			walker.decls[name] = decl
		}
	}

	for decl in ast.decls {
		if ast.tag(decl) != NK_CONST_DECL or ast.lhs(decl) == 0 { continue }

		void walker.acceptable(cx, ast.extra[ast.rhs(decl).to_int() + 2])
	}

	for name in walker.decls.keys().clone() {
		walker.visit(cx, name)
	}
}
