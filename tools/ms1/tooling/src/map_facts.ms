// What the diagram views read about a project: its data types, as the syntax tree
// declares them (src/tooling/facts.c). Each fact names its fields, cases or operations
// as slots, and the project types those slots hold.
import (
	FieldRef,
	decl_name,
	enum_cases,
	fn_flags,
	fn_result,
	interface_methods,
	is_exported,
	is_method,
	is_mutating,
	recv_of,
	type_fields from "./guide.ms",
	GuideFile, Receiver, guide_file, name_of, type_text from "./guide_text.ms",
	extras from "./lint_walk.ms",
	ModuleImports, ViewNode from "./view_tree.ms",
	AST_NONE,
	Ast,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TEST_DECL,
	NK_TRY,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

// The name a declared function is written with: the checker prefixes it with its module
// (`m0__area`) and suffixes an instance with its arguments (`__M3`).
export fn written_name(name &String) String {
	var shown = name.clone()

	if shown.starts_with("m") {
		marker := shown.index_of("__")
		if marker != null and marker > 1 and shown.slice(
			1, marker
		).parse_int() != null {
			shown = shown.slice(marker + 2, shown.length()).clone()
		}
	}

	cut := shown.index_of("__M")
	if cut != null { shown = shown.slice(0, cut).clone() }
	return shown
}

// One source file of the project, by its project-relative path.
export type MapSource {
	path, text String
}

// A typed position of a declaration: a field, a case payload or an operation, and the
// keys of the project types its type names.
export type MapSlot {
	name, ty String
	mutating Bool = false
	refs List[String] = []
	// How a parameter is taken: `copy`, `move`, `hold` or `borrow`; empty when unknown.
	mode String = ""
}

export type MapFact {
	key, file, kind, name String
	exported Bool
	line Int
	slots List[MapSlot] = []
	// A callable's result, its receiver (`var`, `move` or `borrow`) and the offsets of
	// its declaration in the file.
	has_result Bool = false
	result MapSlot = MapSlot("", "")
	receiver String = ""
	from, to Int = 0
	// The keys of the project callables it calls, and the standard functions it uses.
	calls List[String] = []
	external List[String] = []
	// The effects it performs or reaches, sorted.
	effects List[String] = []
	// The type a callable can fail with (empty when it cannot) and how many `?` pass an
	// error up inside it.
	error String = ""
	tries Int = 0
	// How many resources the callable closes at scope end, and whether its result looks
	// at a value it does not own.
	scopes Int = 0
	result_borrow Bool = false
	// The steps of its body, in order.
	flow List[ViewNode] = []
	// The last line the declaration owns: the line before the next declaration, or the
	// file's last line.
	last Int = 0
	// The keys of project callables it names as values (`serve(handler: echo)`): not
	// calls, but their effects are reached.
	refers List[String] = []
}

export type MapModel {
	facts List[MapFact]
	imports List[ModuleImports]
	// The declared effects of the standard functions the facts use, by their label.
	library_effects Map[String, List[String]] = Map[String, List[String]]()
	// The entity ID of each standard function a label names, `@std/os/fs.ms#fn#exists`.
	library_refs Map[String, String] = Map[String, String]()
}

// A parsed source file of the project, by its project-relative path.
export type Parsed {
	path String
	file GuideFile
}

fn line_of(source &String, offset Int) Int {
	bytes := source.view_bytes()
	var line = 1
	for i in 0..offset {
		if bytes[i] == 10 { line += 1 }
	}
	return line
}

fn kind_of(tag UInt8) String {
	if tag == NK_TYPE_DECL { return "type" }
	if tag == NK_ENUM_DECL { return "alternative" }

	return "interface"
}

fn is_data_decl(tag UInt8) Bool {
	return tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL
}

export fn fact_key(file, kind, name &String) String => f"{file}#{kind}#{name}"

// The names a written type mentions, in the order it spells them.
fn type_names(file &GuideFile, node UInt32, var out &List[String]) Void {
	if node == AST_NONE { return }

	ast := file.ast
	tag := ast.tag(node)

	if tag == NK_TYPE_FN {
		fex := ast.lhs(node).to_int()
		for i in 0..ast.extra[fex].to_int() {
			type_names(file, ast.extra[fex + 1 + i], out)
		}
		type_names(file, ast.rhs(node), out)
		return
	}

	if tag != NK_TYPE_REF { return }

	ex := ast.rhs(node).to_int()
	name_id := ast.lhs(node)

	if name_id == 0 {
		type_names(file, ast.extra[ex + 1], out)
		if ast.extra[ex] == 3 { type_names(file, ast.extra[ex + 2], out) }
		return
	}

	out.append(name_of(ast, name_id))
	for arg in extras(ast, ex + 2, ast.extra[ex + 1].to_int()) {
		type_names(file, arg, out)
	}
}

fn field_slot(file &GuideFile, f &FieldRef) MapSlot {
	return MapSlot(name_of(file.ast, f.name), type_text(file, f.type_node, Receiver()))
}

fn field_text(file &GuideFile, f &FieldRef) String {
	return f"{name_of(file.ast, f.name)}: {type_text(file, f.type_node, Receiver())}"
}

fn data_slots(file &GuideFile, decl UInt32) List[MapSlot] {
	ast := file.ast
	tag := ast.tag(decl)
	if tag == NK_TYPE_DECL {
		return type_fields(file, decl).map(f => field_slot(file, f))
	}
	if tag == NK_ENUM_DECL {
		return enum_cases(file, decl).map(
			c => MapSlot(
				name_of(ast, c.name),
				if c.fields.is_empty() {
					""
				} else {
					f"({c.fields.map(f => field_text(file, f)).join(", ")})"
				}
			)
		)
	}

	return interface_methods(file, decl).map(m => operation_slot(file, m))
}

fn operation_slot(file &GuideFile, m UInt32) MapSlot {
	ast := file.ast
	ex := ast.rhs(m).to_int()
	count := ast.extra[ex + 2].to_int()
	params := (0..count).map(
		i => f"{name_of(ast, ast.extra[ex + 3 + 2 * i])}: {type_text(file, ast.extra[ex + 6 + 2 * count + i], Receiver())}"
	)
	result := type_text(file, fn_result(ast, m), Receiver())
	return MapSlot(
		name_of(ast, ast.lhs(m)), f"({params.join(", ")}) {result}", is_mutating(ast, m)
	)
}

// The type nodes a declaration's slots hold, one list per slot.
fn slot_types(file &GuideFile, decl UInt32) List[List[UInt32]] {
	ast := file.ast
	tag := ast.tag(decl)
	if tag == NK_TYPE_DECL {
		return type_fields(file, decl).map(f => [f.type_node])
	}
	if tag == NK_ENUM_DECL {
		return enum_cases(file, decl).map(c => c.fields.map(f => f.type_node))
	}

	return interface_methods(file, decl).map(
		m => {
			ex := ast.rhs(m).to_int()
			count := ast.extra[ex + 2].to_int()
			var nodes = (0..count).map(i => ast.extra[ex + 6 + 2 * count + i])
			nodes.append(fn_result(ast, m))
			return nodes
		}
	)
}

fn directory(path &String) String {
	cut := path.last_index_of("/")
	if cut == null { return "" }

	return path.slice(0, cut + 1)
}

// `./shapes.ms` imported from `src/main.ms` names `src/shapes.ms`.
fn resolve_path(from, path &String) String {
	var parts = List[String]()

	for p in (directory(from) + path).split("/") {
		if p == "." or p.is_empty() { continue }

		if p == ".." and not parts.is_empty() and parts[parts.length() - 1] != ".." {
			parts.pop()
		} else {
			parts.append(p)
		}
	}

	return parts.join("/")
}

fn sorted_unique(paths &List[String]) List[String] {
	sorted := paths.sorted()
	firsts := (0..sorted.length().to_int_wrapping()).filter(
		i => (i == 0 or sorted[i] != sorted[i - 1])
	)
	return firsts.map(i => sorted[i].clone())
}

// The key of the project type `name` names inside `file`: one it declares, or one it
// imports from another project file.
fn resolve_name(files &List[Parsed], at Int, name &String, known &Set[String]) String {
	own := fact_key(files[at].path, "type", name)
	if known.contains(own) { return own }

	for kind in ["alternative", "interface"] {
		key := fact_key(files[at].path, kind, name)
		if known.contains(key) { return key }
	}

	for b in files[at].file.ast.imports() {
		bound := if b.alias.is_empty() { b.orig.clone() } else { b.alias.clone() }
		if bound != name { continue }

		target := resolve_path(files[at].path, b.path)

		for kind in ["type", "alternative", "interface"] {
			key := fact_key(target, kind, b.orig)
			if known.contains(key) { return key }
		}
	}

	return ""
}

// `T!` as the checker shows it: `T!`.
fn shown_type(text &String) String {
	if not text.starts_with("Result[") or not text.ends_with(", Error]") {
		return text.clone()
	}

	inner := text.slice(7, text.length() - 8)
	var depth = 0

	for ch in inner.chars() {
		if ch == "[" { depth += 1 }
		if ch == "]" { depth -= 1 }
		if ch == "," and depth == 0 { return text.clone() }
	}

	return f"{inner}!"
}

fn param_slots(file &GuideFile, decl UInt32) List[MapSlot] {
	ast := file.ast
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 2].to_int()
	return (0..count).map(
		i => MapSlot(
			name_of(ast, ast.extra[ex + 3 + 2 * i]),
			shown_type(type_text(file, ast.extra[ex + 6 + 2 * count + i], Receiver())),
			ast.extra[ex + 6 + 3 * count + i] != 0
		)
	)
}

// The error type a written result carries: `T!E`, `T!` (`Error`) or `Result[T, E]`.
fn error_of(file &GuideFile, node UInt32) String {
	if node == AST_NONE or file.ast.tag(node) != NK_TYPE_REF { return "" }

	ast := file.ast
	ex := ast.rhs(node).to_int()

	if ast.lhs(node) == 0 {
		if ast.extra[ex] != 3 or ast.is_union_type(node) { return "" }
		if ast.extra[ex + 2] == AST_NONE { return "Error" }

		return type_text(file, ast.extra[ex + 2], Receiver())
	}

	if name_of(ast, ast.lhs(node)) != "Result" or ast.extra[ex + 1] != 2 { return "" }

	return type_text(file, extras(ast, ex + 2, 2)[1], Receiver())
}

// How many `?` the declaration spanning `from` to `to` holds.
fn count_tries(ast &Ast, from, to Int) Int {
	var count = 0

	for n in 1..ast.tags.length().to_int_wrapping() {
		if ast.tags[n] != NK_TRY { continue }

		at := ast.spans[n].start.to_int()
		if at >= from and at < to { count += 1 }
	}

	return count
}

// A function, method or test: its parameters, result and receiver.
fn callable_fact(parsed &Parsed, decl UInt32) MapFact {
	file := parsed.file
	ast := file.ast
	span := ast.span(decl)
	line := line_of(file.source, span.start.to_int())

	if ast.tag(decl) == NK_TEST_DECL {
		quoted := name_of(ast, ast.lhs(decl))
		name := if quoted.length() >= 2 and quoted.starts_with("\"") {
			quoted.slice(1, quoted.length() - 1)
		} else {
			quoted.clone()
		}
		return MapFact(
			fact_key(parsed.path, "test", name), parsed.path.clone(), "test", name,
			false, line, from: span.start.to_int(), to: span.end.to_int(),
			tries: count_tries(ast, span.start.to_int(), span.end.to_int())
		)
	}

	name := decl_name(ast, decl)
	recv := recv_of(ast, decl)
	method := is_method(ast, decl)
	flags := fn_flags(ast, decl)
	owner := if method { name_of(ast, recv) } else { "" }
	shown := if method { f"{owner}.{name}" } else { name.clone() }
	kind := if method { "method" } else { "fn" }
	receiver := if not method {
		""
	} else if (flags / 4) % 2 == 1 {
		"var"
	} else if (flags / 8) % 2 == 1 {
		"move"
	} else {
		"borrow"
	}
	return MapFact(
		fact_key(parsed.path, kind, shown), parsed.path.clone(), kind.clone(),
		shown.clone(), flags % 2 == 1, line, param_slots(file, decl), true,
		MapSlot("", shown_type(type_text(file, fn_result(ast, decl), Receiver()))),
		receiver, span.start.to_int(), span.end.to_int(),
		error: error_of(file, fn_result(ast, decl)),
		tries: count_tries(ast, span.start.to_int(), span.end.to_int())
	)
}

fn declared_facts(parsed &Parsed) List[MapFact] {
	file := parsed.file
	ast := file.ast
	var out = List[MapFact]()
	total := line_of(file.source, file.source.length().to_int_wrapping())

	for at in 0..ast.decls.length().to_int_wrapping() {
		decl := ast.decls[at]
		tag := ast.tag(decl)
		last := if at + 1 < ast.decls.length().to_int_wrapping() {
			line_of(file.source, ast.span(ast.decls[at + 1]).start.to_int()) - 1
		} else {
			total
		}

		if tag == NK_FN_DECL or tag == NK_TEST_DECL {
			var fact = callable_fact(parsed, decl)
			fact.last = last
			out.append(fact)
			continue
		}

		if not is_data_decl(tag) { continue }

		kind := kind_of(tag)
		name := decl_name(ast, decl)
		out.append(MapFact(
			fact_key(parsed.path, kind, name), parsed.path.clone(), kind, name,
			is_exported(ast, decl), line_of(file.source, ast.span(decl).start.to_int()),
			data_slots(file, decl), from: ast.span(decl).start.to_int(),
			to: ast.span(decl).end.to_int(), last: last
		))
	}

	return out
}

// The position of the fact `key` names, or none.
export fn fact_at(model &MapModel, key &String) Int? {
	for i in 0..model.facts.length().to_int_wrapping() {
		if model.facts[i].key == key { return i }
	}
	return null
}

fn fact_index(facts &List[MapFact], key &String) Int {
	for i in 0..facts.length().to_int_wrapping() {
		if facts[i].key == key { return i }
	}
	return 0
}

// The keys of the project types the written types `nodes` name, in the order they
// appear.
fn refs_of(
	files &List[Parsed], at Int, nodes &List[UInt32], known &Set[String]
) List[String] {
	var names = List[String]()
	for node in nodes {
		type_names(files[at].file, node, names)
	}

	var refs = List[String]()

	for n in names {
		target := resolve_name(files, at, n, known)
		if not target.is_empty() and not refs.contains(target) {
			refs.append(target)
		}
	}

	return refs
}

// The key of the function or method fact of `decl`.
fn callable_key(parsed &Parsed, decl UInt32) String {
	ast := parsed.file.ast
	name := decl_name(ast, decl)
	if not is_method(ast, decl) { return fact_key(parsed.path, "fn", name) }

	return fact_key(parsed.path, "method", f"{name_of(ast, recv_of(ast, decl))}.{name}")
}

fn attach_refs(files &List[Parsed], var facts &List[MapFact]) Void {
	var known = Set[String]()
	for f in facts {
		known.add(f.key.clone())
	}

	for at in 0..files.length().to_int_wrapping() {
		file := files[at].file
		ast := file.ast

		for decl in ast.decls {
			tag := ast.tag(decl)
			if not is_data_decl(tag) { continue }

			key := fact_key(files[at].path, kind_of(tag), decl_name(ast, decl))
			types := slot_types(file, decl)
			at_fact := fact_index(facts, key)
			for s in 0..types.length().to_int_wrapping() {
				facts[at_fact].slots[s].refs = refs_of(files, at, types[s], known)
			}
		}

		for decl in ast.decls {
			if ast.tag(decl) != NK_FN_DECL { continue }

			at_fact := fact_index(facts, callable_key(files[at], decl))
			ex := ast.rhs(decl).to_int()
			count := ast.extra[ex + 2].to_int()

			for i in 0..count {
				node := ast.extra[ex + 6 + 2 * count + i]
				facts[at_fact].slots[i].refs = refs_of(files, at, [node], known)
			}

			facts[at_fact].result.refs = refs_of(
				files, at, [fn_result(ast, decl)], known
			)
		}
	}
}

// The facts of parsed project files, sorted by key, and what each file imports.
export fn map_facts_of(files &List[Parsed]) MapModel {
	var facts = List[MapFact]()
	var imports = List[ModuleImports]()

	for parsed in files {
		facts.extend(declared_facts(parsed))
		imports.append(ModuleImports(
			parsed.path.clone(), sorted_unique(parsed.file.ast.import_paths())
		))
	}

	attach_refs(files, facts)
	facts.sort((a, b) => a.key.compare(b.key))
	imports.sort((a, b) => a.file.compare(b.file))
	return MapModel(facts, imports)
}

// The facts of the project's files. A file that does not parse contributes nothing.
export fn map_facts(sources &List[MapSource]) MapModel {
	var files = List[Parsed]()

	for s in sources {
		ast := parse(0, s.text)
		if not ast.diags.is_empty() { continue }

		files.append(Parsed(s.path.clone(), guide_file(s.path, s.text, ast)))
	}

	return map_facts_of(files)
}
