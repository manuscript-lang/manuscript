// The document `ms map --view inspect` prints: a checked project's locals, the digest
// of every source, entities, call sites and statements, as pretty JSON with a closing
// newline (src/tooling/inspect_document.c). Ids are built from names and paths, so they
// stay the same when unrelated code changes. A fact's id is `file#kind#name`, a call's
// `file#call#offset`, a local's `file#local#owner.name@offset`.
import (
	Bytes from "@std/bytes.ms",
	sha256 from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",

	directives_above, directives_header, source_lines from "./effect_directives.ms",
	decl_name, is_exported from "./guide.ms",
	json_compact, json_pretty from "./json_out.ms",
	children from "./lint_walk.ms",
	declared_at,
	interface_label,
	method_label,
	owner_of,
	relative from "./map_calls.ms",
	MapFact, MapModel, fact_key, written_name from "./map_facts.ms",
	is_recv_move_flag from "@hir/check_helpers.ms",
	HK_CALL,
	HK_ENUM_INIT,
	HK_FOR_LIST,
	HK_FOR_RANGE,
	HK_IFACE_CALL,
	HK_LIST_NEW,
	HK_LOCAL_DEF,
	HK_MAP_NEW,
	HK_PRINT,
	HK_RES_ERR,
	HK_RES_OK,
	HK_STRUCT_INIT,
	HirFunc,
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	Ast,
	NK_BLOCK,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_FN_DECL,
	NK_IDENT,
	NK_IMPORT_DECL,
	NK_MEMBER,
	NK_TEST_DECL,
	NK_TYPE_ALIAS,
	NK_VOID_STMT from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// A source offset: its line and column, a tab counting four columns.
type Place {
	line, column Int
}

fn place_of(source String, offset Int) Place {
	bytes := source.view_bytes()
	var line = 1
	var column = 1

	for i in 0..offset {
		if bytes[i] == 10 {
			line += 1
			column = 1
		} else if bytes[i] == 9 {
			column += 4
		} else {
			column += 1
		}
	}

	return Place(line, column)
}

// The offset of the first line break at or after `start`, or the end of the text.
fn line_end(source String, start Int) Int {
	bytes := source.view_bytes()
	var at = if start < bytes.length() { start } else { bytes.length() }
	while at < bytes.length() and bytes[at] != 10 and bytes[at] != 13 {
		at += 1
	}
	return if at > start { at } else { start }
}

// The document, as the JSON encoder writes it: field order is member order, an absent
// optional is left out.
type JsonSpan {
	file String
	start, end, line, column Int
}

type JsonLocal {
	checker_id, name String
	type String
	span JsonSpan
}

type JsonSource {
	file, sha256 String
}

type JsonEntity {
	id, kind, name String
	// Every member after the optional `type` has a default, so it can stay optional.
	type String? = null
	span JsonSpan = JsonSpan("", 0, 0, 0, 0)
	exported Bool = false
	effects, reach, permits List[String]? = null
}

type JsonSite {
	id, owner, target, kind String
	span JsonSpan
}

type JsonDocument {
	locals List[JsonLocal]
	format Int
	build_id String
	sources List[JsonSource]
	entities List[JsonEntity]
	calls List[JsonSite]
	statements List[JsonSpan]
}

fn json_span(file, source String, offset Int) JsonSpan {
	at := place_of(source, offset)
	return JsonSpan(file.clone(), offset, line_end(source, offset), at.line, at.column)
}

// One module of the project, as the document names it.
type Source {
	file, text String
}

type Local {
	id, name, ty, file, source String
	offset Int
}

type Site {
	id, owner, target, kind, file, source String
	offset Int
}

type Statement {
	file, source String
	offset Int
}

// What the document lists.
type Inspection {
	sources List[Source]
	locals List[Local]
	facts List[MapFact]
	texts Map[String, String]
	calls List[Site]
	statements List[Statement]
}

// `fn(Int) Int` as the checker shows a function's type.
fn fn_type(hir HirModule, f HirFunc) String {
	params := f.param_types.map(t => type_show(hir, t)).join(", ")
	return f"fn({params}) {type_show(hir, f.ret_type)}"
}

// The path a library module is named by: `@std/core.ms`.
fn library_path(graph ProjectGraph, path String) String {
	root := if graph.stdlib_root.ends_with("/") {
		graph.stdlib_root.clone()
	} else {
		graph.stdlib_root + "/"
	}
	if not path.starts_with(root) { return path.clone() }

	return "@std/" + path.slice(root.length(), path.length())
}

// The offset of the first whole word `name` at or after `from` in `bytes`, or -1.
fn find_word(bytes Bytes, name String, from Int) Int {
	want := name.view_bytes()
	var at = from

	while at + want.length() <= bytes.length() {
		var same = true
		for i in 0..want.length() {
			if bytes[at + i] != want[i] { same = false }
		}

		before := at == 0 or not is_word(bytes[at - 1])
		end := at + want.length()
		after := end == bytes.length() or not is_word(bytes[end])
		if same and before and after { return at }

		at += 1
	}

	return -1
}

// The parameter names' offsets of the declaration at `from` in `source`: each name, in
// order, inside the first parenthesized list.
fn param_offsets(source String, from Int, names List[String]) List[Int] {
	var found = List[Int]()
	bytes := source.view_bytes()
	var at = from
	while at < bytes.length() and bytes[at] != 40 {
		at += 1
	}

	for name in names {
		next := find_word(bytes, name, at)
		if next < 0 { return found }

		found.append(next)
		at = next + name.length()
	}

	return found
}

fn is_word(b UInt8) Bool {
	return (
		(b >= 97 and b <= 122)
		or (b >= 65 and b <= 90)
		or (b >= 48 and b <= 57)
		or b == 95
	)
}

// The function of `hir` whose declaration holds the offset `at` of file `file`, or -1.
fn func_at(hir HirModule, file, at Int) Int {
	for i in 0..hir.funcs.length() {
		f := hir.funcs[i]
		if (
			f.adapter_of < 0
			and f.span.file.to_int() == file
			and f.span.start.to_int() <= at
			and at < f.span.end.to_int()
		) {
			return i
		}
	}

	return -1
}

fn collect_locals(
	graph ProjectGraph,
	hir HirModule,
	paths List[String],
	var out List[Local],
) Void {
	var defined = Map[String, Int]()

	for n in 1..hir.tags.length() {
		if (
			hir.tags[n] != HK_LOCAL_DEF
			and hir.tags[n] != HK_FOR_RANGE
			and hir.tags[n] != HK_FOR_LIST
		) {
			continue
		}

		span := hir.spans[n]
		owner := func_at(hir, span.file.to_int(), span.start.to_int())
		if owner < 0 { continue }

		defined[f"{owner}:{hir.a[n]}"] = span.start.to_int()
	}

	for i in 0..hir.funcs.length() {
		f := hir.funcs[i]
		file := f.span.file.to_int()
		if file >= paths.length() or paths[file].is_empty() { continue }

		// An adapter's locals are not written anywhere in the source.
		if f.adapter_of >= 0 { continue }

		source := graph.modules[file].source
		owner := written_name(f.name)
		starts := param_offsets(source, f.span.start.to_int(), f.param_names)

		for l in 0..f.local_names.length() {
			fallback := defined.get(f"{i}:{l}") or f.span.start.to_int()
			at := if l < starts.length() { starts[l] } else { fallback }
			out.append(
				Local(
					f"{paths[file]}#local#{owner}.{f.local_names[l]}@{at}",
					f.local_names[l].clone(),
					type_show(hir, f.local_types[l]),
					paths[file].clone(),
					source.clone(),
					at,
				)
			)
		}
	}
}

// The call and construction sites of the project's code, one per source offset.
fn collect_calls(
	graph ProjectGraph,
	hir HirModule,
	model MapModel,
	paths List[String],
	var out List[Site],
) Void {
	var seen = Set[String]()
	var reached = Set[String]()
	names := member_names(graph, paths)
	var synthetic = Set[UInt32]()
	for call in hir.synthetic_calls {
		synthetic.add(call)
	}

	for n in 1..hir.tags.length() {
		tag := hir.tags[n]
		if synthetic.contains(n.to_uint32() or 0) { continue }
		if (
			tag != HK_CALL
			and tag != HK_IFACE_CALL
			and tag != HK_PRINT
			and tag != HK_STRUCT_INIT
			and tag != HK_ENUM_INIT
			and tag != HK_RES_OK
			and tag != HK_RES_ERR
			and tag != HK_LIST_NEW
			and tag != HK_MAP_NEW
		) {
			continue
		}

		site := hir.spans[n]
		file := site.file.to_int()
		if file >= paths.length() or paths[file].is_empty() { continue }

		// A call written `x.name(..)` is at its name.
		key := f"{file}:{site.start}"
		offset := names.get(key) or site.start.to_int()
		owner := owner_of(model, paths[file], offset)
		if owner < 0 { continue }

		id := f"{paths[file]}#call#{offset}"
		if seen.contains(id) { continue }

		var target = ""
		var kind = "function"

		if tag == HK_PRINT {
			target = "@std/core.ms#fn#print"
		} else if tag == HK_IFACE_CALL {
			target = interface_label(hir, n)
			kind = "operation"
		} else if tag == HK_CALL {
			callee := hir.funcs[hir.a[n].to_int()]
			cfile := callee.span.file.to_int()

			if cfile < paths.length() and not paths[cfile].is_empty() {
				at := declared_at(model, paths[cfile], callee.span.start.to_int())
				if at < 0 { continue }

				target = model.facts[at].key.clone()
				if at >= 0 and model.facts[at].kind == "method" { kind = "operation" }
			} else if method_label(hir, callee) != null {
				target = method_label(hir, callee) or ""
				kind = "operation"
			} else {
				target = f"{library_path(graph, graph.modules[cfile].path)}#fn#{written_name(callee.name)}"
			}
		} else {
			target = type_show(hir, hir.tys[n])
			kind = "construct"
		}

		seen.add(id.clone())
		if tag == HK_CALL {
			reached.add(key.clone())
		}
		out.append(
			Site(
				id,
				model.facts[owner].key.clone(),
				target,
				kind,
				paths[file].clone(),
				graph.modules[file].source.clone(),
				offset,
			)
		)
	}

	collect_operations(graph, hir, model, paths, names, reached, out)
}

// The call nodes written `receiver.name(..)`, by file and call start: the offset of the
// name after the dot, where the C command reports the call.
fn member_names(graph ProjectGraph, paths List[String]) Map[String, Int] {
	var names = Map[String, Int]()

	for m in 0..graph.modules.length() {
		if paths[m].is_empty() { continue }

		ast := graph.modules[m].ast

		for i in 1..ast.tags.length() {
			node := i.to_uint32() or 0
			if ast.tag(node) != NK_CALL_EXPR or ast.tag(
				ast.lhs(node)
			) != NK_MEMBER { continue }

			names[f"{m}:{ast.span(node).start}"] = ast.span(
				ast.lhs(node)
			).start.to_int()
		}
	}

	return names
}

// The method calls the checker resolved to no function: operations of built-in types,
// reported as `Receiver.name` from the operation it recorded on the call's node.
fn collect_operations(
	graph ProjectGraph,
	hir HirModule,
	model MapModel,
	paths List[String],
	names Map[String, Int],
	reached Set[String],
	var out List[Site],
) Void {
	for node in hir.operations.keys().sorted() {
		span := hir.spans[node.to_int()]
		m := span.file.to_int()
		if m >= paths.length() or paths[m].is_empty() { continue }
		if reached.contains(
			f"{m}:{span.start}"
		) { continue }

		offset := span.start.to_int()
		owner := owner_of(model, paths[m], offset)
		if owner < 0 { continue }

		out.append(
			Site(
				f"{paths[m]}#call#{offset}",
				model.facts[owner].key.clone(),
				(hir.operations.get(node) or "").clone(),
				"operation",
				paths[m].clone(),
				graph.modules[m].source.clone(),
				offset,
			)
		)
	}
}

// Whether `f` is a `fn move T.close() Void!`: what makes a type close at scope end.
fn is_closer(graph ProjectGraph, hir HirModule, f HirFunc) Bool {
	if type_show(hir, f.ret_type) != "Void!" { return false }

	ast := graph.modules[f.span.file.to_int()].ast

	for decl in ast.decls {
		if ast.tag(
			decl
		) != NK_FN_DECL or ast.span(
			decl
		).start != f.span.start { continue }
		return is_recv_move_flag(ast.extra[ast.rhs(decl).to_int() + 1])
	}

	return false
}

// The bindings closed where their scope ends, and the reads of the module's constants:
// the sites that are not calls.
fn collect_closes(
	graph ProjectGraph,
	hir HirModule,
	model MapModel,
	paths List[String],
	var out List[Site],
) Void {
	for n in 1..hir.tags.length() {
		if hir.tags[n] != HK_LOCAL_DEF { continue }

		span := hir.spans[n]
		file := span.file.to_int()
		if file >= paths.length() or paths[file].is_empty() { continue }

		owner_fn := func_at(hir, file, span.start.to_int())
		owner := owner_of(model, paths[file], span.start.to_int())
		if owner_fn < 0 or owner < 0 { continue }

		ty := type_show(hir, hir.funcs[owner_fn].local_types[hir.a[n].to_int()])
		want := f"{ty}__close"
		closers := hir.funcs.filter(
			f => (written_name(f.name) == want and is_closer(graph, hir, f))
		)
		if closers.is_empty() { continue }

		closer := closers[0]
		cfile := closer.span.file.to_int()
		at := if cfile < paths.length() and not paths[cfile].is_empty() {
			declared_at(model, paths[cfile], closer.span.start.to_int())
		} else {
			-1
		}
		target := if at >= 0 { model.facts[at].key.clone() } else { f"{ty}.close" }
		out.append(
			Site(
				f"{paths[file]}#cleanup#{span.start}",
				model.facts[owner].key.clone(),
				target,
				"cleanup",
				paths[file].clone(),
				graph.modules[file].source.clone(),
				span.start.to_int(),
			)
		)
	}
}

// The constants a module can read by name, each with the id of its entity: its own, and
// the ones it imports.
fn constant_targets(graph ProjectGraph, paths List[String], m Int) Map[String, String] {
	var targets = Map[String, String]()
	ast := graph.modules[m].ast

	for decl in ast.decls {
		if ast.tag(decl) != NK_CONST_DECL { continue }

		name := decl_name(ast, decl)
		targets[name.clone()] = fact_key(paths[m], "constant", name)
	}

	for decl in ast.decls {
		if ast.tag(decl) != NK_IMPORT_DECL { continue }

		at := ast.lhs(decl).to_int()
		var cursor = at + 1

		for _group in 0..ast.extra[at].to_int() {
			spec := ast.strings.get(ast.extra[cursor]).clone()
			count := ast.extra[cursor + 1].to_int()
			target := graph.modules[m].spec_to_dep.get(spec)

			for i in 0..count {
				orig := ast.strings.get(ast.extra[cursor + 2 + i * 2]).clone()
				alias_id := ast.extra[cursor + 3 + i * 2]
				alias := if alias_id == 0 {
					orig.clone()
				} else {
					ast.strings.get(alias_id).clone()
				}
				if target == null { continue }

				found := graph.modules[target.to_int()].ast
				file := if paths[target.to_int()].is_empty() {
					library_path(graph, graph.modules[target.to_int()].path)
				} else {
					paths[target.to_int()].clone()
				}
				for other in found.decls {
					if (
						found.tag(other) == NK_CONST_DECL
						and decl_name(found, other) == orig
					) {
						targets[alias.clone()] = fact_key(file, "constant", orig)
					}
				}
			}

			cursor += 2 + count * 2
		}
	}

	return targets
}

// The reads of a module-level constant of the same file in the bodies of its callables.
fn collect_constants(
	graph ProjectGraph,
	hir HirModule,
	model MapModel,
	paths List[String],
	var out List[Site],
) Void {
	for m in 0..graph.modules.length() {
		if paths[m].is_empty() { continue }

		ast := graph.modules[m].ast
		targets := constant_targets(graph, paths, m)
		if targets.is_empty() { continue }

		for id in 1..ast.tags.length() {
			if ast.tag(
				id.to_uint32() or 0
			) != NK_IDENT { continue }

			node := id.to_uint32() or 0
			name := ast.strings.get(ast.lhs(node)).clone()
			target := targets.get(name)
			if target == null { continue }

			offset := ast.span(node).start.to_int()
			owner := owner_of(model, paths[m], offset)
			if owner < 0 { continue }

			owner_fn := func_at(hir, m, offset)
			if owner_fn >= 0 and hir.funcs[owner_fn].local_names.contains(
				name
			) { continue }

			out.append(
				Site(
					f"{paths[m]}#call#{offset}",
					model.facts[owner].key.clone(),
					target.clone(),
					"constant",
					paths[m].clone(),
					graph.modules[m].source.clone(),
					offset,
				)
			)
		}
	}
}

// The statements under `id`, in walk order: each child of a block, then the statements
// inside it.
fn statements_in(ast Ast, id UInt32, var out List[UInt32]) Void {
	is_block := ast.tag(id) == NK_BLOCK

	for kid in children(ast, id) {
		if kid == 0 { continue }

		if is_block and ast.tag(kid) != NK_VOID_STMT { out.append(kid) }
		statements_in(ast, kid, out)
	}
}

fn collect_statements(
	graph ProjectGraph,
	paths List[String],
	var out List[Statement],
) Void {
	for m in 0..graph.modules.length() {
		if paths[m].is_empty() { continue }

		ast := graph.modules[m].ast
		var nodes = List[UInt32]()

		for decl in ast.decls {
			tag := ast.tag(decl)
			if tag != NK_FN_DECL and tag != NK_TEST_DECL { continue }

			statements_in(ast, decl, nodes)
		}

		for node in nodes {
			out.append(
				Statement(
					paths[m].clone(),
					graph.modules[m].source.clone(),
					ast.span(node).start.to_int(),
				)
			)
		}
	}
}

// The module-level constants and type aliases of the project, which the map model does
// not hold as facts.
// One impl per type and file that declares methods, at its first method.
fn impl_entities(model MapModel) List[MapFact] {
	var seen = Set[String]()
	var out = List[MapFact]()

	for f in model.facts {
		if f.kind != "method" { continue }

		owner := f.name.slice(0, f.name.index_of(".") or 0)
		key := fact_key(f.file, "impl", owner)
		if seen.contains(key) { continue }

		seen.add(key.clone())
		out.append(
			MapFact(
				key,
				f.file.clone(),
				"impl",
				owner,
				false,
				f.line,
				from: f.from,
				to: f.to,
			)
		)
	}

	return out
}

fn plain_entities(graph ProjectGraph, paths List[String]) List[MapFact] {
	var out = List[MapFact]()

	for m in 0..graph.modules.length() {
		if paths[m].is_empty() { continue }

		ast := graph.modules[m].ast

		for decl in ast.decls {
			tag := ast.tag(decl)
			if tag != NK_CONST_DECL and tag != NK_TYPE_ALIAS { continue }

			kind := if tag == NK_CONST_DECL { "constant" } else { "alias" }
			name := decl_name(ast, decl)
			out.append(
				MapFact(
					fact_key(paths[m], kind, name),
					paths[m].clone(),
					kind.clone(),
					name,
					is_exported(ast, decl),
					0,
					from: ast.span(decl).start.to_int(),
					to: ast.span(decl).end.to_int(),
				)
			)
		}
	}

	return out
}

// The `allow_effect` patterns of a callable's own scope, as written: the ones above its
// declaration, else the ones of its file's header.
fn permits_of(f MapFact, text String) List[String] {
	if f.kind != "fn" and f.kind != "method" { return [] }

	lines := source_lines(text)
	own := directives_above(lines, f.line)
	if own.has_allow { return own.allow.clone() }

	header := directives_header(lines)
	return if header.has_allow { header.allow.clone() } else { [] }
}

// Where an entity is reported: a method at its name, not at its `fn`.
fn entity_offset(f MapFact, text String) Int {
	if f.kind != "method" { return f.from }

	owner := f.name.slice(0, f.name.index_of(".") or 0)
	found := find_word(text.to_bytes(), owner, f.from)
	return if found < 0 { f.from } else { found }
}

fn entity_type(hir HirModule, model MapModel, f MapFact, paths List[String]) String {
	if f.kind != "fn" { return "" }

	for i in 0..hir.funcs.length() {
		fn_ := hir.funcs[i]
		file := fn_.span.file.to_int()
		if (
			file < paths.length()
			and paths[file] == f.file
			and fn_.span.start.to_int() == f.from
		) {
			return fn_type(hir, fn_)
		}
	}

	return ""
}

fn json_entity(
	f MapFact,
	hir HirModule,
	model MapModel,
	paths List[String],
	text String,
) JsonEntity {
	ty := entity_type(hir, model, f, paths)
	permits := permits_of(f, text)
	return JsonEntity(
		f.key.clone(),
		f.kind.clone(),
		f.name.clone(),
		type: if ty.is_empty() { null } else { ty },
		span: json_span(f.file, text, entity_offset(f, text)),
		exported: f.exported,
		effects: if f.effects.is_empty() { null } else { f.effects.clone() },
		reach: if f.effects.is_empty() { null } else { f.effects.clone() },
		permits: if permits.is_empty() { null } else { permits },
	)
}

fn document_of(
	build_id String,
	inspection Inspection,
	hir HirModule,
	model MapModel,
	paths List[String],
) JsonDocument {
	return JsonDocument(
		inspection.locals.map(
			l => JsonLocal(
				l.id.clone(),
				l.name.clone(),
				l.ty.clone(),
				json_span(l.file, l.source, l.offset),
			)
		),
		2,
		build_id.clone(),
		inspection.sources.map(
			s => JsonSource(
				s.file.clone(),
				hex_encode(sha256(s.text.to_bytes())),
			)
		),
		inspection.facts.map(
			f => json_entity(f, hir, model, paths, inspection.texts[f.file])
		),
		inspection.calls.map(
			c => JsonSite(
				c.id.clone(),
				c.owner.clone(),
				c.target.clone(),
				c.kind.clone(),
				json_span(c.file, c.source, c.offset),
			)
		),
		inspection.statements.map(s => json_span(s.file, s.source, s.offset)),
	)
}

// The inspect document of a checked project, `root` being the directory its files are
// shown relative to.
export fn inspect_document(
	graph ProjectGraph,
	hir HirModule,
	model MapModel,
	root String,
) String! {
	var paths = List[String]()
	var sources = List[Source]()
	var texts = Map[String, String]()

	for m in graph.modules {
		if m.is_stdlib {
			paths.append("")
			continue
		}

		shown := relative(root, m.path)
		paths.append(shown.clone())
		sources.append(Source(shown.clone(), m.source.clone()))
		texts[shown.clone()] = m.source.clone()
	}

	sources.sort((a, b) => a.file.compare(b.file))

	var locals = List[Local]()
	collect_locals(graph, hir, paths, locals)
	locals.sort((a, b) => a.id.compare(b.id))

	var calls = List[Site]()
	collect_calls(graph, hir, model, paths, calls)
	collect_closes(graph, hir, model, paths, calls)
	collect_constants(graph, hir, model, paths, calls)
	calls.sort((a, b) => a.id.compare(b.id))

	var statements = List[Statement]()
	collect_statements(graph, paths, statements)

	var facts = model.facts.clone()
	facts.extend(plain_entities(graph, paths))
	facts.extend(impl_entities(model))
	facts.sort((a, b) => a.key.compare(b.key))

	inspection := Inspection(sources, locals, facts, texts, calls, statements)
	compact := json_compact(document_of("", inspection, hir, model, paths))?
	build_id := hex_encode(sha256(compact.to_bytes()))
	pretty := json_pretty(document_of(build_id, inspection, hir, model, paths))?
	return ok(pretty + "\n")
}
