// Name occurrences of one module: every declaration and use of a name, each use tied to
// the declaration it refers to, by walking scopes over the packed AST. Editors build
// go-to-definition, references and highlights on it; the lint rules and the checker can
// ask the same question. Names the module imports, members (`a.b`) and match pattern
// bindings are not resolved here.
import (
	children from "./lint_walk.ms",
	Ast,
	NK_ASSIGN,
	NK_BLOCK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_FOR,
	NK_IDENT,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_LAMBDA,
	NK_LET,
	NK_MATCH,
	NK_TYPED_BIND,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL,
	NK_TYPE_REF,
	NK_VAR from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	TK_IDENT, TokenList from "@syntax/token.ms",
)

export OCC_TOP UInt8 := 0
export OCC_PARAM UInt8 := 1
export OCC_LOCAL UInt8 := 2
export OCC_IMPORT UInt8 := 3
export OCC_TYPE_PARAM UInt8 := 4
// A method name where its declaration writes it; calls are not tied to it.
export OCC_METHOD UInt8 := 5
// A field of a record type, and a case of an enum, where their declarations write them.
export OCC_FIELD UInt8 := 6
export OCC_CASE UInt8 := 7

// One name an import brings in: where the import path names it (`orig`), and where it
// is bound here (`local`, after `as` when there is one).
export type ImportName {
	spec, orig, local String
	orig_start, local_start Int
}

// The names the imports of `ast` bind, in source order.
export fn import_names(ast &Ast, source &String) List[ImportName] {
	var out = List[ImportName]()
	var from = 0

	for decl in ast.decls {
		if ast.tag(decl) != NK_IMPORT_DECL { continue }

		ex := ast.lhs(decl).to_int()
		var at = ex + 1

		for _group in 0..ast.extra[ex].to_int() {
			spec := ast.strings.get(ast.extra[at]).clone()
			count := ast.extra[at + 1].to_int()
			at += 2

			for _name in 0..count {
				orig_id := ast.extra[at]
				orig := ast.strings.get(orig_id).clone()
				alias_id := ast.extra[at + 1]
				at += 2

				orig_start := find_name(source, from, orig)
				if orig_start < 0 { continue }

				from = orig_start + orig.view_bytes().length().to_int_wrapping()

				var local = orig.clone()
				var local_start = orig_start

				if alias_id != 0 and alias_id != orig_id {
					local = ast.strings.get(alias_id).clone()
					local_start = find_name(source, from, local)
					if local_start < 0 { continue }

					from = local_start + local.view_bytes().length().to_int_wrapping()
				}

				out.append(
					ImportName(
						spec.clone(), orig, local, orig_start, local_start
					)
				)
			}

			// Skip the path, which may spell a name.
			quoted := source.slice(
				from.to_uint64_wrapping(), source.length()
			).index_of(f"\"{spec}\"")
			if quoted != null { from += (quoted + spec.length() + 2).to_int_wrapping() }
		}
	}

	return out
}

// One occurrence: the bytes it covers and the declaration it names. A declaration
// refers to itself (`start == def_start`); a name that resolves to nothing has
// `def_start == -1`.
export type Occurrence {
	start, end Int
	name String
	def_start, def_end Int
	kind UInt8
}

type Binding {
	start, end Int
	kind UInt8
}

fn is_word(b UInt8) Bool {
	return (
		(b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122)
		or b == 95
	)
}

// The offset of the first identifier token spelled `name` at or after `from`, or -1:
// unlike `find_name`, it does not stop at the name in a comment or string.
export fn find_identifier(source &String, from Int, name &String) Int {
	return identifier_in(lex(0, source).tokens, source, from, name)
}

fn identifier_in(tokens &TokenList, source &String, from Int, name &String) Int {
	for i in 0..tokens.kinds.length().to_int_wrapping() {
		a := tokens.starts[i].to_int()
		if a < from or tokens.kinds[i] != TK_IDENT { continue }
		if (
			source.slice(
				a.to_uint64_wrapping(), tokens.ends[i].to_int().to_uint64_wrapping()
			) == name
		) {
			return a
		}
	}

	return -1
}

// The offset of the first whole-word `name` at or after `from`, or -1.
export fn find_name(source &String, from Int, name &String) Int {
	bytes := source.view_bytes()
	want := name.view_bytes()
	if want.length() == 0 { return -1 }

	var i = from

	while i + want.length().to_int_wrapping() <= bytes.length().to_int_wrapping() {
		var same = true

		for k in 0..want.length().to_int_wrapping() {
			if (
				bytes.get((i + k).to_uint64_wrapping()) != want.get(
					k.to_uint64_wrapping()
				)
			) {
				same = false
				break
			}
		}

		after := i + want.length().to_int_wrapping()
		if (
			same
			and (
				i == 0 or not is_word(bytes.get((i - 1).to_uint64_wrapping()))
			)
			and (
				after >= bytes.length().to_int_wrapping()
				or not is_word(bytes.get(after.to_uint64_wrapping()))
			)
		) {
			return i
		}

		i += 1
	}

	return -1
}

type Resolver {
	ast Ast
	source String
	tokens TokenList
	scopes List[Map[String, Binding]]
	out List[Occurrence]
	// The type parameters met so far, by declaration and name.
	type_params Map[String, Binding] = Map[String, Binding]()
	// A name to find the scope of: when it is used, the bindings visible there are
	// kept in `visible`, innermost first.
	probe String = ""
	visible List[Occurrence] = []
}

fn var Resolver.declare(name &String, start, end Int, kind UInt8) Void {
	self.out.append(Occurrence(
		start: start, end: end, name: name.clone(), def_start: start, def_end: end,
		kind: kind
	))

	top := self.scopes.length().to_int_wrapping() - 1
	self.scopes[top].add(name.clone(), Binding(start: start, end: end, kind: kind))
}

// Keeps the bindings visible now.
fn var Resolver.see() Void {
	var seen = Set[String]()
	var i = self.scopes.length().to_int_wrapping() - 1

	while i >= 0 {
		for e in self.scopes[i].entries() {
			if seen.contains(e.key) { continue }

			seen.add(e.key.clone())
			self.visible.append(Occurrence(
				start: e.value.start, end: e.value.end, name: e.key.clone(),
				def_start: e.value.start, def_end: e.value.end, kind: e.value.kind
			))
		}

		i -= 1
	}
}

fn var Resolver.use(name &String, start, end Int) Void {
	if not self.probe.is_empty() and name == self.probe { self.see() }

	var i = self.scopes.length().to_int_wrapping() - 1

	while i >= 0 {
		found := self.scopes[i].get(name)

		if found != null {
			self.out.append(Occurrence(
				start: start, end: end, name: name.clone(), def_start: found.start,
				def_end: found.end, kind: found.kind
			))
			return
		}

		i -= 1
	}
}

fn var Resolver.declare_local(node, name_id UInt32, kind UInt8) Void {
	if name_id == 0 { return }

	name := self.ast.strings.get(name_id).clone()
	at := find_name(self.source, self.ast.span(node).start.to_int(), name)
	if at < 0 { return }

	self.declare(name, at, at + name.view_bytes().length().to_int_wrapping(), kind)
}

fn var Resolver.walk(node UInt32) Void {
	if node == 0 { return }

	tag := self.ast.tag(node)

	if tag == NK_BLOCK {
		self.scopes.append(Map[String, Binding]())
		for child in children(self.ast, node) {
			self.walk(child)
		}
		void self.scopes.pop()
		return
	}

	if tag == NK_FOR {
		self.walk_for(node)
		return
	}

	if tag == NK_MATCH {
		self.walk_match(node)
		return
	}

	if tag == NK_ASSIGN and self.ast.lhs(node) != 0 {
		name := self.ast.strings.get(self.ast.lhs(node)).clone()
		start := identifier_in(
			self.tokens, self.source, self.ast.span(node).start.to_int(), name
		)
		if start >= 0 {
			self.use(name, start, start + name.view_bytes().length().to_int_wrapping())
		}
	}

	if tag == NK_LAMBDA {
		self.walk_lambda(node)
		return
	}

	// A function declared in a block is a local the body can call itself through.
	if tag == NK_FN_DECL {
		self.declare_local(node, self.ast.lhs(node), OCC_LOCAL)
		self.walk_fn(node)
		return
	}

	if tag == NK_IDENT {
		span := self.ast.span(node)
		self.use(
			self.ast.strings.get(self.ast.lhs(node)).clone(), span.start.to_int(),
			span.end.to_int()
		)
		return
	}

	if tag == NK_CALL {
		name := self.ast.strings.get(self.ast.lhs(node)).clone()
		start := self.ast.span(node).start.to_int()
		self.use(name, start, start + name.view_bytes().length().to_int_wrapping())
	}

	for child in children(self.ast, node) { self.walk(child) }

	// A binding is visible after its initialiser.
	if tag == NK_LET or tag == NK_VAR or tag == NK_TYPED_BIND {
		self.declare_local(node, self.ast.lhs(node), OCC_LOCAL)
	}
}

// The names a pattern binds: the identifiers inside the parentheses of a case pattern.
fn Resolver.bindings(pattern UInt32, inside Bool, var out &List[UInt32]) Void {
	if pattern == 0 { return }

	tag := self.ast.tag(pattern)

	if tag == NK_IDENT and inside and self.ast.lhs(pattern) != 0 {
		out.append(pattern)
		return
	}

	if tag == NK_CALL_EXPR {
		ex := self.ast.rhs(pattern).to_int()
		for k in 0..self.ast.extra[ex].to_int() {
			self.bindings(self.ast.extra[ex + 1 + k], true, out)
		}
	}
}

fn var Resolver.walk_match(node UInt32) Void {
	ex := self.ast.rhs(node).to_int()
	self.walk(self.ast.lhs(node))

	for arm in 0..self.ast.extra[ex].to_int() {
		pattern := self.ast.extra[ex + 1 + arm * 2]
		body := self.ast.extra[ex + 2 + arm * 2]
		self.scopes.append(Map[String, Binding]())

		var bound = List[UInt32]()
		self.bindings(pattern, false, bound)

		for id in bound {
			span := self.ast.span(id)
			self.declare(
				self.ast.strings.get(self.ast.lhs(id)).clone(),
				span.start.to_int(),
				span.start.to_int() + self.ast.strings.get(
					self.ast.lhs(id)
				).view_bytes().length().to_int_wrapping(),
				OCC_LOCAL,
			)
		}

		self.walk(body)
		void self.scopes.pop()
	}
}

fn var Resolver.walk_for(node UInt32) Void {
	ex := self.ast.rhs(node).to_int()
	self.walk(self.ast.extra[ex])
	self.scopes.append(Map[String, Binding]())
	self.declare_local(node, self.ast.lhs(node), OCC_LOCAL)
	self.walk(self.ast.extra[ex + 1])
	void self.scopes.pop()
}

fn var Resolver.walk_lambda(node UInt32) Void {
	ex := self.ast.lhs(node).to_int()
	self.scopes.append(Map[String, Binding]())

	var from = self.ast.span(node).start.to_int()

	for i in 0..self.ast.extra[ex].to_int() {
		name := self.ast.strings.get(self.ast.extra[ex + 1 + i]).clone()
		at := find_name(self.source, from, name)
		if at < 0 { continue }

		self.declare(
			name, at, at + name.view_bytes().length().to_int_wrapping(), OCC_PARAM
		)
		from = at + name.view_bytes().length().to_int_wrapping()
	}

	self.walk(self.ast.rhs(node))
	void self.scopes.pop()
}

// Every named type written in the module: a type parameter of the declaration around
// it, a top-level or imported name, or a name nothing declares here (a built-in type;
// its `def_start` is -1).
fn var Resolver.walk_types() Void {
	for id in 1..self.ast.tags.length().to_int_wrapping() {
		node := id.to_uint32() or 0
		if self.ast.tag(node) != NK_TYPE_REF or self.ast.lhs(node) == 0 { continue }

		name := self.ast.strings.get(self.ast.lhs(node)).clone()
		start := self.ast.span(node).start.to_int()
		at := find_name(self.source, start, name)
		if at < 0 or at > start + 2 { continue }

		self.type_use(name, at, self.decl_around(start))
	}
}

// A use of type `name` written at `at` inside top-level declaration `decl` (or 0): a
// type parameter of it, a top-level or imported name, or a name nothing declares here
// (a built-in type; its `def_start` is -1).
fn var Resolver.type_use(name &String, at Int, decl UInt32) Void {
	if not self.probe.is_empty() and name == self.probe { self.see() }

	end := at + name.view_bytes().length().to_int_wrapping()
	var def = Binding(start: -1, end: -1, kind: OCC_TOP)
	found := self.scopes[0].get(name)
	if found != null { def = found.clone() }

	if decl != 0 and self.ast.type_params(decl).contains(name) {
		key := f"{decl}:{name}"
		bound := self.type_params.get(key)

		if bound == null {
			own := find_name(self.source, self.ast.span(decl).start.to_int(), name)
			declared := self.receiver_param(decl, name)
			first := if declared >= 0 { declared } else { own }
			if first < 0 { return }

			fresh := Binding(
				start: first, end: first + name.view_bytes().length().to_int_wrapping(),
				kind: OCC_TYPE_PARAM
			)
			self.type_params[key] = fresh.clone()
			self.out.append(Occurrence(
				start: fresh.start, end: fresh.end, name: name.clone(),
				def_start: fresh.start, def_end: fresh.end, kind: OCC_TYPE_PARAM
			))
			def = fresh
		} else {
			def = bound.clone()
		}
	}

	if at == def.start { return }

	self.out.append(Occurrence(
		start: at, end: end, name: name.clone(), def_start: def.start, def_end: def.end,
		kind: def.kind
	))
}

// Where the type declared in this file gives the parameter that method `decl` names
// `name` in its receiver (`fn Box[T].keep()` for `type Box[T]`), or -1.
fn Resolver.receiver_param(decl UInt32, name &String) Int {
	if self.ast.tag(decl) != NK_FN_DECL { return -1 }

	ex := self.ast.rhs(decl).to_int()
	idx := ex + 4 + self.ast.extra[ex + 2].to_int() * 2
	if idx >= self.ast.extra.length().to_int_wrapping() or self.ast.extra[idx] == 0 {
		return -1
	}

	recv := self.ast.strings.get(self.ast.extra[idx]).clone()
	position := self.ast.type_params(decl).index_of(name)
	if position == null { return -1 }

	for owner in self.ast.decls {
		tag := self.ast.tag(owner)
		if tag != NK_TYPE_DECL and tag != NK_ENUM_DECL { continue }
		if self.ast.strings.get(self.ast.lhs(owner)) != recv { continue }

		given := self.ast.type_params(owner)
		if position >= given.length() { return -1 }

		named := find_name(self.source, self.ast.span(owner).start.to_int(), recv)
		if named < 0 { return -1 }

		return find_name(
			self.source, named + recv.view_bytes().length().to_int_wrapping(),
			given[position]
		)
	}

	return -1
}

// The receiver type and the name of every method declaration, where they are written.
fn var Resolver.walk_methods() Void {
	for decl in self.ast.decls.clone() {
		if self.ast.tag(decl) != NK_FN_DECL { continue }

		ex := self.ast.rhs(decl).to_int()
		idx := ex + 4 + self.ast.extra[ex + 2].to_int() * 2
		if idx >= self.ast.extra.length().to_int_wrapping() or self.ast.extra[idx] == 0 {
			continue
		}

		recv := self.ast.strings.get(self.ast.extra[idx]).clone()
		name := self.ast.strings.get(self.ast.lhs(decl)).clone()
		start := self.ast.span(decl).start.to_int()
		recv_at := find_name(self.source, start, recv)
		if recv_at < 0 { continue }

		self.type_use(recv, recv_at, decl)

		name_at := find_name(
			self.source, recv_at + recv.view_bytes().length().to_int_wrapping(), name
		)
		if name_at < 0 { continue }

		end := name_at + name.view_bytes().length().to_int_wrapping()
		self.out.append(Occurrence(
			start: name_at, end: end, name: name, def_start: name_at, def_end: end,
			kind: OCC_METHOD
		))
	}
}

// The fields of every record type and the cases of every enum, where they are written.
fn var Resolver.walk_members() Void {
	tokens := self.tokens

	for decl in self.ast.decls.clone() {
		tag := self.ast.tag(decl)
		if tag != NK_TYPE_DECL and tag != NK_ENUM_DECL { continue }

		ex := self.ast.rhs(decl).to_int()
		count := self.ast.extra[ex + 1].to_int()
		var from = self.ast.span(decl).start.to_int()
		from = find_name(
			self.source, from, self.ast.strings.get(self.ast.lhs(decl)).clone()
		)
		if from < 0 { continue }

		var at = ex + 2

		for _i in 0..count {
			name := self.ast.strings.get(self.ast.extra[at]).clone()
			first := identifier_in(tokens, self.source, from, name)
			if first < 0 { break }

			from = first + name.view_bytes().length().to_int_wrapping()
			self.out.append(Occurrence(
				start: first, end: from, name: name, def_start: first, def_end: from,
				kind: if tag == NK_TYPE_DECL { OCC_FIELD } else { OCC_CASE }
			))

			if tag == NK_TYPE_DECL {
				at += 3
			} else {
				// A case: its name, its field count, and what the fields take.
				fields := self.ast.extra[at + 1].to_int()

				for k in 0..fields {
					field := self.ast.strings.get(
						self.ast.extra[at + 2 + k * 2]
					).clone()
					written := identifier_in(tokens, self.source, from, field)
					if written < 0 { break }

					from = written + field.view_bytes().length().to_int_wrapping()
					self.out.append(Occurrence(
						start: written, end: from, name: field, def_start: written,
						def_end: from, kind: OCC_FIELD
					))
				}

				at += 2 + fields * 2
			}
		}
	}
}

// The top-level declaration whose text holds `at`, or 0.
fn Resolver.decl_around(at Int) UInt32 {
	for decl in self.ast.decls {
		span := self.ast.span(decl)
		if at >= span.start.to_int() and at < span.end.to_int() { return decl }
	}

	return 0
}

fn var Resolver.walk_fn(decl UInt32) Void {
	ex := self.ast.rhs(decl).to_int()
	count := self.ast.extra[ex + 2].to_int()
	self.scopes.append(Map[String, Binding]())

	var from = self.ast.span(decl).start.to_int()
	from = (
		find_name(self.source, from, self.ast.strings.get(self.ast.lhs(decl)).clone())
		+ 1
	)

	for i in 0..count {
		name := self.ast.strings.get(self.ast.extra[ex + 3 + i * 2]).clone()
		at := find_name(self.source, from, name)
		if at < 0 { continue }

		self.declare(
			name, at, at + name.view_bytes().length().to_int_wrapping(), OCC_PARAM
		)
		from = at + name.view_bytes().length().to_int_wrapping()
	}

	self.walk(self.ast.extra[ex + 3 + count * 2])
	void self.scopes.pop()
}

// Every occurrence of a name in `ast` (parsed from `source`), in source order of
// discovery.
export fn occurrences(ast &Ast, source &String) List[Occurrence] {
	return resolve(ast, source, "").out.clone()
}

// The bindings in scope where the name `probe` is used, innermost first; each stands
// for its own declaration.
export fn visible_at(ast &Ast, source, probe &String) List[Occurrence] {
	return resolve(ast, source, probe).visible.clone()
}

fn resolve(ast &Ast, source, probe &String) Resolver {
	var r = Resolver(
		ast: ast.clone(), source: source.clone(), tokens: lex(0, source).tokens,
		scopes: [Map[String, Binding]()], out: [], probe: probe.clone()
	)

	for item in import_names(ast, source) {
		end := item.local_start + item.local.view_bytes().length().to_int_wrapping()
		r.declare(item.local, item.local_start, end, OCC_IMPORT)
	}

	for decl in ast.decls {
		tag := ast.tag(decl)
		is_named := (
			tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL
			or tag == NK_TYPE_ALIAS or tag == NK_CONST_DECL or tag == NK_EXTERN_TYPE
		)

		if is_named or tag == NK_FN_DECL {
			if tag == NK_FN_DECL {
				ex := ast.rhs(decl).to_int()
				pc := ast.extra[ex + 2].to_int()
				if (
					ex + 3 + pc * 2 + 1 < ast.extra.length().to_int_wrapping()
					and ast.extra[ex + 3 + pc * 2 + 1] != 0
				) {
					continue
				}
			}

			r.declare_local(decl, ast.lhs(decl), OCC_TOP)
		}
	}

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_FN_DECL {
			r.walk_fn(decl)
		} else if tag == NK_CONST_DECL {
			for child in children(ast, decl) {
				r.walk(child)
			}
		} else if tag == NK_INTERFACE_DECL {
			// A member is a signature: its parameters have no body to be read in.
			ex := ast.rhs(decl).to_int()
			for k in 0..ast.extra[ex + 1].to_int() {
				r.walk_fn(ast.extra[ex + 2 + k])
			}
		}
	}

	r.walk_types()
	r.walk_methods()
	r.walk_members()
	return r
}
