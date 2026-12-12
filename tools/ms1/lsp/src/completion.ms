// ms: allow_effect std.system.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// `textDocument/completion`. The word under the cursor is replaced by a marker name and
// the document is checked: the scope walk shows the bindings visible at the marker and
// the checker the type of what a member is taken from.
import (
	path as lexical_path from "@std/os/path.ms",

	import_edit, import_spec from "./actions.ms",
	Item,
	call_text,
	completion_item,
	function_snippet,
	is_word,
	item_order,
	name_matches from "./completion_item.ms",
	function_detail from "./declaration_text.ms",
	Checked, binding_type, checked, import_target, node_text from "./hover.ms",
	receiver_type from "./members.ms",
	methods_of from "./methods.ms",
	encode from "./protocol.ms",
	Importable, StdIndex, importables from "./std_index.ms",
	Position, line_starts, offset_at, range_between from "./text.ms",
	Open, text_of_file, workspace_files from "./workspace.ms",
	type_show from "@hir/type_show.ms",
	is_enum_ty, is_struct_ty, struct_idx from "@hir/types.ms",
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_IDENT,
	NK_INTERFACE_DECL,
	NK_MEMBER,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	TK_EOF, TK_LBRACE, TK_NEWLINE, TK_RPAREN from "@syntax/token.ms",
	OCC_IMPORT,
	OCC_LOCAL,
	OCC_PARAM,
	OCC_TOP,
	Occurrence,
	visible_at from "@tooling/occurrences.ms",
)

MARKER String := "__manuscript_completion"
PRIMITIVE_TYPES List[String] := [
	"Bool", "Int", "Float", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16",
	"UInt32", "UInt64", "Float32", "Float64", "String", "Void", "Never"
]
PRELUDE_TYPES List[String] := [
	"Equal", "Stringable", "Comparable", "Hashable", "Clonable", "Nullable", "Result",
	"Error", "List", "Map", "Set", "ListEntry", "MapEntry"
]
STATEMENT_WORDS List[String] := [
	"var", "if", "else", "for", "while", "match", "return", "break", "continue"
]
TOP_WORDS List[String] := [
	"fn", "type", "enum", "interface", "import", "export", "extern", "test", "bench"
]
// The LSP kinds the items use.
KIND_METHOD Int := 2
KIND_FUNCTION Int := 3
KIND_FIELD Int := 5
KIND_VARIABLE Int := 6
KIND_CLASS Int := 7
KIND_KEYWORD Int := 14
KIND_ENUM_MEMBER Int := 20
KIND_CONSTANT Int := 21

type Completer {
	snippets Bool
	prefix String
	type_context Bool
	items List[Item] = []
	seen Set[String] = Set[String]()
}

fn var Completer.add(
	name &String, kind Int, detail &String, priority Int, insert, docs &String
) Void {
	if not name_matches(name, self.prefix) or name.starts_with(MARKER) { return }
	if self.seen.contains(name) { return }

	self.seen.add(name.clone())

	rank := f"{priority / 10}{priority % 10}_{name}"
	snippet := self.snippets and (insert.contains("${") or insert.contains("$0"))
	self.items.append(Item(
		label: name.clone(), detail: detail.clone(), documentation: docs.clone(),
		sort: rank, insert: insert.clone(), kind: kind,
		format: if snippet { 2 } else { 1 }
	))
}

// The text a callable inserts: with placeholders for the parameters that have no
// default, when snippets are supported.
// Offers `item`, a name another module exports, with the edit that imports it.
fn var Completer.offer(item &Importable, source &String) Void {
	name := item.name
	if not name_matches(name, self.prefix) or self.seen.contains(name) { return }
	if self.type_context and not item.is_type { return }

	self.seen.add(name.clone())

	insert := if self.snippets { item.call.clone() } else { item.plain.clone() }
	snippet := self.snippets and (insert.contains("${") or insert.contains("$0"))
	statement := f"import {name} from \"{item.path}\""
	self.items.append(Item(
		label: name.clone(), detail: f"— {item.path}",
		documentation: item.documentation.clone(), sort: f"04_{name}", insert: insert,
		kind: item.kind, format: if snippet { 2 } else { 1 },
		additional: [import_edit(source, statement)]
	))
}

// Offers the names the bundled library and the project's other files export, which the
// document does not import yet.
fn var Completer.add_offers(
	path, source &String, std &StdIndex, docs &List[Open], roots &List[String]
) Void {
	for item in std.importable { self.offer(item, source) }

	base := lexical_path(path).dirname().text

	for file in workspace_files(docs, roots) {
		if file == path { continue }

		spec := import_spec(base, file)
		if spec == null { continue }

		text := text_of_file(docs, file)
		if text == null or not name_matches(text, self.prefix) { continue }

		for item in importables(parse(0, text), text, spec) {
			self.offer(item, source)
		}
	}
}

fn var Completer.add_function(
	source &String, ast &Ast, decl UInt32, at Int, name, docs &String, priority Int
) Void {
	insert := if self.snippets { function_snippet(ast, decl, name) } else { name.clone() }
	self.add(
		name, KIND_FUNCTION, function_detail(source, at, name), priority, insert, docs
	)
}

// The text before `start` on its line is blank.
fn blank_before(source &String, start Int) Bool {
	var at = start

	while (
		at > 0
		and source.slice(
			(at - 1).to_uint64_wrapping(), at.to_uint64_wrapping()
		) != "\n"
	) {
		at -= 1

		c := source.slice(at.to_uint64_wrapping(), (at + 1).to_uint64_wrapping())
		if c != " " and c != "\t" and c != "\r" { return false }
	}

	return true
}

fn keyword_template(word &String) String? {
	if word == "interface" {
		return "interface ${1:Name} {\n    ${0:fn operation() Void}\n}"
	}
	if word == "fn" { return "fn ${1:name}(${2}) ${3:Void} {\n    ${0:return}\n}" }
	if word == "type" { return "type ${1:Name} {\n    ${0:field String}\n}" }
	if word == "enum" { return "enum ${1:Name} {\n    ${0:Ready}\n}" }
	if word == "if" { return "if ${1:condition} {\n    $0\n}" }
	if word == "for" { return "for ${1:item} in ${2:items} {\n    $0\n}" }
	if word == "test" { return "test \"${1:name}\" {\n    ${0:return}\n}" }
	if word == "bench" { return "bench \"${1:name}\" {\n    ${0:return}\n}" }

	return null
}

fn var Completer.add_keywords(source &String, start Int, bound &List[String]) Void {
	if blank_before(source, start) {
		top := (
			start == 0
			or source.slice(
				(start - 1).to_uint64_wrapping(), start.to_uint64_wrapping()
			) == "\n"
		)
		words := if top { TOP_WORDS.clone() } else { STATEMENT_WORDS.clone() }

		for word in words {
			template := if self.snippets { keyword_template(word) } else { null }
			self.add(word, KIND_KEYWORD, "", 5, template or f"{word} ", "")
		}

		if not top and self.snippets {
			self.add(
				"if :=", KIND_KEYWORD, "", 5,
				"if ${1:value} := ${2:optional} {\n    $0\n}", ""
			)
		}
	}

	if not self.type_context {
		for word in ["true", "false", "void", "fn", "not"] {
			self.add(word, KIND_KEYWORD, "", 5, word, "")
		}
		return
	}

	for group in [PRIMITIVE_TYPES.clone(), PRELUDE_TYPES.clone()] {
		for word in group {
			if not bound.contains(word) {
				self.add(word, KIND_CLASS, "", 3, word, "")
			}
		}
	}
}

// The cases of the enum declared at `decl`, offered as members or as names.
fn var Completer.add_cases(source &String, ast &Ast, decl UInt32, priority Int) Void {
	owner := ast.strings.get(ast.lhs(decl)).clone()
	ex := ast.rhs(decl).to_int()
	var at = ex + 2

	for _c in 0..ast.extra[ex + 1].to_int() {
		name := ast.strings.get(ast.extra[at]).clone()
		fields := ast.extra[at + 1].to_int()

		if fields == 0 {
			self.add(name, KIND_ENUM_MEMBER, "", priority, name, "")
			at += 2
			continue
		}

		var labels = List[String]()
		var kinds = List[String]()

		for k in 0..fields {
			labels.append(ast.strings.get(ast.extra[at + 2 + k * 2]).clone())
			kinds.append(node_text(ast, source, ast.extra[at + 3 + k * 2]))
		}

		skip := labels.map(l => false)
		insert := if self.snippets { call_text(name, [], labels, skip) } else { name.clone() }
		detail := "fn(" + kinds.join(", ") + f") {owner}"
		self.add(name, KIND_ENUM_MEMBER, detail, priority, insert, "")
		at += 2 + fields * 2
	}
}

fn type_detail(ast &Ast, decl UInt32) String {
	name := ast.strings.get(ast.lhs(decl)).clone()
	params := ast.type_params(decl)
	return if params.is_empty() { name } else { f"{name}[{params.join(", ")}]" }
}

fn var Completer.add_type(ast &Ast, decl UInt32, docs &String) Void {
	name := ast.strings.get(ast.lhs(decl)).clone()
	params := ast.type_params(decl)
	var insert = name.clone()

	if self.type_context and self.snippets and not params.is_empty() {
		insert += "["

		for i in 0..params.length().to_int_wrapping() {
			if i > 0 { insert += ", " }
			insert += "${" + f"{i + 1}:" + params[i] + "}"
		}

		insert += "]"
	}

	self.add(name, KIND_CLASS, type_detail(ast, decl), 2, insert, docs)
}

fn is_type_decl(tag UInt8) Bool {
	return (
		tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL
		or tag == NK_TYPE_ALIAS or tag == NK_EXTERN_TYPE
	)
}

// The top-level declaration of `ast` whose name is written at `at`.
fn declared_at(source &String, ast &Ast, at Int) UInt32 {
	for decl in ast.decls {
		if ast.lhs(decl) == 0 { continue }
		if ast.span(decl).start.to_int() > at or ast.span(decl).end.to_int() <= at {
			continue
		}

		return decl
	}

	return 0
}

// Offers declaration `decl` of `ast`, which is written in `source`.
fn var Completer.add_declaration(source &String, ast &Ast, decl UInt32, at Int) Void {
	tag := ast.tag(decl)
	name := ast.strings.get(ast.lhs(decl)).clone()

	if is_type_decl(tag) {
		self.add_type(ast, decl, "")
		if not self.type_context and tag == NK_ENUM_DECL {
			self.add_cases(source, ast, decl, 2)
		}
		return
	}

	if self.type_context { return }

	if tag == NK_CONST_DECL {
		self.add(name, KIND_CONSTANT, "", 2, name, "")
	} else if tag == NK_FN_DECL {
		self.add_function(source, ast, decl, at, name, "", 2)
	}
}

fn var Completer.add_scope(
	path, source &String, overlay &Map[String, String], ast &Ast,
	found &List[Occurrence], done &Checked?
) Void {
	for hit in found {
		if hit.kind == OCC_PARAM or hit.kind == OCC_LOCAL {
			if self.type_context { continue }

			shown := binding_type(done, ast, source, hit) or ""
			self.add(hit.name, KIND_VARIABLE, shown, 0, hit.name, "")
		} else if hit.kind == OCC_TOP {
			decl := declared_at(source, ast, hit.def_start)
			if decl != 0 {
				self.add_declaration(source, ast, decl, hit.def_start)
			}
		} else if hit.kind == OCC_IMPORT {
			target := import_target(path, source, overlay, ast, hit.def_start)
			if target == null or target.decl == 0 { continue }

			self.add_declaration(target.source, target.ast, target.decl, target.at)
		}
	}
}

// Whether the cursor is where a type is written: after a function header's `)`, or in
// the braces' head of a declaration.
fn in_type_position(source &String, start Int) Bool {
	var at = start
	while (
		at > 0
		and (
			source.slice(
				(at - 1).to_uint64_wrapping(), at.to_uint64_wrapping()
			) == " "
			or source.slice(
				(at - 1).to_uint64_wrapping(), at.to_uint64_wrapping()
			) == "\t"
		)
	) {
		at -= 1
	}
	if at == 0 { return false }

	var from = at
	while (
		from > 0
		and source.slice(
			(from - 1).to_uint64_wrapping(), from.to_uint64_wrapping()
		) != "\n"
	) {
		from -= 1
	}

	line := source.slice(from.to_uint64_wrapping(), at.to_uint64_wrapping())
	tokens := lex(0, line).tokens
	var words = List[String]()
	var last = 0

	for i in 0..tokens.kinds.length().to_int_wrapping() {
		kind := tokens.kinds[i]
		if kind == TK_NEWLINE or kind == TK_EOF { continue }

		words.append(
			line.slice(
				tokens.starts[i].to_int().to_uint64_wrapping(),
				tokens.ends[i].to_int().to_uint64_wrapping()
			).clone()
		)
		last = i
	}

	if words.is_empty() { return false }

	header := words[0] == "fn" or words[0] == "export" or words[0] == "extern"
	kind := tokens.kinds[last]
	if kind == TK_LBRACE { return header or words.length() == 2 }
	if kind == TK_RPAREN { return header }

	return false
}

// The members of the value written before the marked member name.
fn var Completer.add_members(
	source &String, ast &Ast, done &Checked, std &StdIndex, target UInt32
) Void {
	span := ast.span(target)
	ty := receiver_type(done.hir, done.file, span.start, span.end)
	if ty == null { return }

	shown := type_show(done.hir, ty)
	if shown.contains("<error>") { return }

	// A type parameter standing in a generic body (an interface without operations)
	// offers nothing.
	if is_struct_ty(ty) {
		item := done.hir.structs[struct_idx(ty)]
		if item.is_iface and item.iface_methods.is_empty() { return }
	}

	if is_struct_ty(ty) or is_enum_ty(ty) {
		self.add_derived(shown)
	}

	for item in methods_of(done.graph, std, shown) {
		insert := if self.snippets {
			call_text(item.name, [], item.labels, item.skip)
		} else {
			item.name.clone()
		}
		self.add(item.name, KIND_METHOD, item.detail, 0, insert, item.docs)
	}

	if is_struct_ty(ty) {
		item := done.hir.structs[struct_idx(ty)]

		for i in 0..item.field_names.length().to_int_wrapping() {
			name := item.field_names[i].clone()
			self.add(
				name, KIND_FIELD, type_show(done.hir, item.field_types[i]), 0, name, ""
			)
		}
	}
}

// The cases of the enum named by `target`, when it names one.
fn var Completer.add_enum_cases(source &String, ast &Ast, target UInt32) Bool {
	if ast.tag(target) != NK_IDENT { return false }

	name := ast.strings.get(ast.lhs(target))

	for decl in ast.decls {
		if ast.tag(decl) != NK_ENUM_DECL or ast.strings.get(ast.lhs(decl)) != name {
			continue
		}

		self.add_cases(source, ast, decl, 0)
		return true
	}

	return false
}

// `clone` and `to_string`, which a record or enum has without declaring either.
fn var Completer.add_derived(shown &String) Void {
	for name in ["clone", "to_string"] {
		result := if name == "clone" { shown.clone() } else { "String" }
		insert := if self.snippets { f"{name}()$0" } else { name.clone() }
		self.add(name, KIND_METHOD, f"fn() {result}", 0, insert, "")
	}
}

// The marked member name of `ast`: the value written before it.
fn marked_target(ast &Ast) UInt32 {
	for id in 1..ast.tags.length().to_int_wrapping() {
		node := id.to_uint32() or 0
		if ast.tag(node) != NK_MEMBER { continue }
		if ast.strings.get(ast.rhs(node)) == MARKER { return ast.lhs(node) }
	}

	return 0
}

// Whether `offset` is inside a comment or a string literal of its line: 1 for a
// comment, 2 for a string, else 0.
fn literal_at(source &String, offset Int) Int {
	var from = offset
	while (
		from > 0
		and source.slice(
			(from - 1).to_uint64_wrapping(), from.to_uint64_wrapping()
		) != "\n"
	) {
		from -= 1
	}

	line := source.slice(from.to_uint64_wrapping(), offset.to_uint64_wrapping())
	bytes := line.view_bytes()
	var in_string = false
	var i = 0

	while i < bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping()).to_int()

		if in_string and b == 92 {
			i += 2
			continue
		}

		if b == 34 { in_string = not in_string }
		if (
			not in_string and b == 47 and i + 1 < bytes.length().to_int_wrapping()
			and bytes.get((i + 1).to_uint64_wrapping()) == 47
		) {
			return 1
		}

		i += 1
	}

	return if in_string { 2 } else { 0 }
}

// The `textDocument/completion` result.
export fn completion(
	path, source &String, overlay &Map[String, String], std &StdIndex,
	position &Position, snippets Bool, docs &List[Open], roots &List[String]
) String {
	offset := offset_at(source, position, false)
	if offset == null or literal_at(source, offset) != 0 { return "[]" }

	bytes := source.view_bytes()
	var start = offset
	while start > 0 and is_word(bytes.get((start - 1).to_uint64_wrapping())) {
		start -= 1
	}

	var end = offset
	while (
		end < bytes.length().to_int_wrapping()
		and is_word(bytes.get(end.to_uint64_wrapping()))
	) {
		end += 1
	}

	member := start > 0 and bytes.get((start - 1).to_uint64_wrapping()) == 46
	call_written := (
		end < bytes.length().to_int_wrapping()
		and bytes.get(end.to_uint64_wrapping()) == 40
	)
	var c = Completer(
		snippets: snippets and not call_written,
		prefix: source.slice(
			start.to_uint64_wrapping(), offset.to_uint64_wrapping()
		).clone(),
		type_context: not member and in_type_position(source, start),
	)
	suffix := if not c.type_context and not call_written { "()" } else { "" }
	marked := (
		source.slice(0, start.to_uint64_wrapping()) + MARKER + suffix
		+ source.slice(end.to_uint64_wrapping(), source.length())
	)
	var changed = overlay.clone()
	changed[path.clone()] = marked.clone()

	ast := parse(0, marked)
	found := visible_at(ast, marked, MARKER)
	var needs_check = member
	for hit in found {
		if hit.kind == OCC_LOCAL or hit.kind == OCC_PARAM { needs_check = true }
	}

	var done Checked? = null
	if needs_check { done = checked(path, changed) }

	if member {
		target := marked_target(ast)

		if target != 0 and not c.add_enum_cases(marked, ast, target) {
			checked_here := done.clone()
			if checked_here != null {
				c.add_members(marked, ast, checked_here, std, target)
			}
		}
	} else {
		c.add_scope(path, marked, changed, ast, found, done)

		bound := found.map(h => h.name.clone())
		c.add_keywords(source, start, bound)
		c.add_offers(path, source, std, docs, roots)
	}

	c.items.sort(item_order)

	range := range_between(source, line_starts(source), start, end)
	return encode(c.items.map(i => completion_item(i, range.clone())))
}
