// The project symbols `ms search` lists beside the standard library's: the declared
// functions, methods, types, enums, constants and interface operations of a checked
// project whose names fit a query, each with its place, header, comment, effects and
// uses (src/cli/search_project.c). Uses come from the scope resolution of
// `occurrences.ms` within a module, from the imports that bring a name into another,
// and from the calls the checker resolved to a function.
import (
	declaration_comment_in from "./doc_comment.ms",
	directives_above, directives_header, source_lines from "./effect_directives.ms",
	format_source from "./fmt.ms",
	decl_name, interface_methods from "./guide.ms",
	guide_file, name_of from "./guide_text.ms",
	declared_at, relative from "./map_calls.ms",
	MapModel from "./map_facts.ms",
	Occurrence, find_name, import_names, occurrences from "./occurrences.ms",
	one_spaced, symbol_name_rank from "./search_text.ms",
	HK_CALL, HirDeclType, HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// A project symbol that fits a query. `kind_number` is the language-server symbol kind
// (type 5, interface 11, enum 10, function 12, constant 14), which breaks ties.
export type ProjectMatch {
	name, kind, path String
	line, column, kind_number, rank Int
	signature, doc, effects String = ""
	uses List[String] = []
}

// One declaration found in a module: its name, where the name stands, and what it is.
type Declared {
	module Int
	name, kind String
	kind_number, start, at Int
}

type Place {
	line, column Int
}

// The line and column (both 1-based, the column in UTF-16 units) of a byte offset.
fn place_of(source &String, offset Int) Place {
	bytes := source.view_bytes()
	var line = 1
	var column = 1

	for i in 0..offset {
		b := bytes.get(i.to_uint64_wrapping())

		if b == 10 {
			line += 1
			column = 1
		} else if b < 128 or (b >= 192 and b < 240) {
			column += 1
		} else if b >= 240 {
			column += 2
		}
	}

	return Place(line, column)
}

fn shown_place(path &String, at &Place) String => f"{path}:{at.line}:{at.column}"

// The declarations of module `m` that a search can name, in source order.
fn declared_in(graph &ProjectGraph, m Int) List[Declared] {
	module := graph.modules[m]
	ast := module.ast
	file := guide_file("", module.source, ast.clone())
	var found = List[Declared]()

	for decl in ast.decls {
		tag := ast.tag(decl)
		is_type := (
			tag == NK_TYPE_DECL or tag == NK_TYPE_ALIAS or tag == NK_ENUM_DECL
			or tag == NK_INTERFACE_DECL or tag == NK_CONST_DECL or tag == NK_FN_DECL
		)
		if not is_type { continue }

		start := ast.span(decl).start.to_int()
		name := decl_name(ast, decl)
		at := find_name(module.source, start, name)
		if at < 0 { continue }

		kind := if tag == NK_ENUM_DECL {
			"enum"
		} else if tag == NK_CONST_DECL {
			"const"
		} else if tag == NK_FN_DECL {
			"fn"
		} else {
			"type"
		}
		number := if tag == NK_ENUM_DECL {
			10
		} else if tag == NK_CONST_DECL {
			14
		} else if tag == NK_FN_DECL {
			12
		} else if tag == NK_INTERFACE_DECL {
			11
		} else {
			5
		}
		found.append(Declared(m, name, kind, number, start, at))
		if tag != NK_INTERFACE_DECL { continue }

		for op in interface_methods(file, decl) {
			op_name := name_of(ast, ast.lhs(op))
			op_at := find_name(module.source, ast.span(op).start.to_int(), op_name)
			if op_at >= 0 {
				found.append(
					Declared(
						m, op_name, "fn", 12, ast.span(op).start.to_int(), op_at
					)
				)
			}
		}
	}

	return found
}

// Where the header of a function ends: the body's `{` or `...`, or the end of the
// line, outside brackets and strings.
fn header_end(source &String, from Int) Int {
	bytes := source.view_bytes()
	var depth = 0
	var i = from

	while i < bytes.length().to_int_wrapping() {
		c := bytes.get(i.to_uint64_wrapping())

		if c == 34 {
			i += 1

			while (
				i < bytes.length().to_int_wrapping()
				and bytes.get(i.to_uint64_wrapping()) != 34
				and bytes.get(i.to_uint64_wrapping()) != 10
			) {
				if bytes.get(i.to_uint64_wrapping()) == 92 { i += 1 }
				i += 1
			}
		} else if c == 40 or c == 91 {
			depth += 1
		} else if c == 41 or c == 93 {
			if depth > 0 { depth -= 1 }
		} else if depth == 0 and (c == 123 or c == 10) {
			return i
		} else if (
			depth == 0 and c == 46 and i + 2 < bytes.length().to_int_wrapping()
			and bytes.get((i + 1).to_uint64_wrapping()) == 46
			and bytes.get((i + 2).to_uint64_wrapping()) == 46
		) {
			return i
		}

		i += 1
	}

	return bytes.length().to_int_wrapping()
}

// The written header of the function declared on the line holding `offset`, laid out as
// the formatter would: `fn Shape.area() Int => width * height`. A header the formatter
// cannot read (an interface operation has no body) keeps its source words.
fn declaration_header(source &String, offset Int) String {
	bytes := source.view_bytes()
	var start = offset
	while start > 0 and bytes.get((start - 1).to_uint64_wrapping()) != 10 {
		start -= 1
	}
	while (
		start < offset
		and (
			bytes.get(start.to_uint64_wrapping()) == 32
			or bytes.get(start.to_uint64_wrapping()) == 9
		)
	) {
		start += 1
	}

	raw := source.slice(
		start.to_uint64_wrapping(), header_end(source, offset).to_uint64_wrapping()
	).trim()
	if raw.is_empty() { return "" }

	formatted := format_source(raw + " {\n}\n")
	if not formatted.ok { return raw.clone() }

	text := formatted.text.trim()
	cut := text.last_index_of("{")
	if cut == null { return raw.clone() }

	return text.slice(0, cut).trim().clone()
}

// `NAME Type` for the declaration `d` among `known`: a constant with the type the checker
// gave it, an alias with its target. Empty when the checker recorded none.
fn typed_header(hir &HirModule, known &List[HirDeclType], d &Declared) String {
	for c in known {
		if c.file.to_int() == d.module and c.name == d.name {
			return f"{d.name} {type_show(hir, c.ty)}"
		}
	}
	return ""
}

fn first_sentence(doc &String) String {
	cut := doc.index_of(". ")
	if cut == null { return doc.clone() }

	return doc.slice(0, cut + 1).clone()
}

// The `effects:` text of a function: what it reaches and what its scope permits.
fn effects_text(model &MapModel, shown, source &String, start, line Int) String {
	at := declared_at(model, shown, start)
	if at < 0 { return "" }

	effects := model.facts[at].effects
	var text = if effects.is_empty() {
		"effects: pure (ambient authority only)"
	} else {
		f"effects: {effects.join(", ")}"
	}
	lines := source_lines(source)
	own := directives_above(lines, line)
	header := directives_header(lines)
	allowed := if own.has_allow {
		own.allow.clone()
	} else if header.has_allow {
		header.allow.clone()
	} else {
		[]
	}
	if not allowed.is_empty() { text += f"  permits: {allowed.join(", ")}" }
	return text
}

// The places that use each declaration, as `path:line:column`.
type Uses {
	// The occurrences of each module, by module index.
	found List[List[Occurrence]]
	shown List[String]
	graph ProjectGraph
	hir HirModule
}

// Every place that names `d`: within its module by scope resolution, in another module
// through the import that brings it in, and at the calls the checker resolved to it.
fn uses_of(uses &Uses, d &Declared) List[String] {
	var places = List[String]()
	own := uses.graph.modules[d.module]
	for hit in uses.found[d.module] {
		if hit.def_start == d.at and hit.start != d.at {
			places.append(
				shown_place(
					uses.shown[d.module], place_of(own.source, hit.start)
				)
			)
		}
	}

	for m in 0..uses.graph.modules.length().to_int_wrapping() {
		if m == d.module or uses.shown[m].is_empty() { continue }

		other := uses.graph.modules[m]

		for name in import_names(other.ast, other.source) {
			target := other.spec_to_dep.get(name.spec)
			if target == null or target.to_int() != d.module or name.orig != d.name {
				continue
			}

			places.append(
				shown_place(
					uses.shown[m], place_of(other.source, name.orig_start)
				)
			)
			for hit in uses.found[m] {
				if hit.def_start == name.local_start and hit.start != name.local_start {
					places.append(
						shown_place(
							uses.shown[m], place_of(other.source, hit.start)
						)
					)
				}
			}
		}
	}

	for n in 1..uses.hir.tags.length().to_int_wrapping() {
		if uses.hir.tags[n] != HK_CALL { continue }

		callee := uses.hir.funcs[uses.hir.a[n].to_int()]
		if (
			callee.span.file.to_int() != d.module
			or callee.span.start.to_int() != d.start
		) {
			continue
		}

		site := uses.hir.spans[n]
		file := site.file.to_int()
		if file >= uses.shown.length().to_int_wrapping() or uses.shown[file].is_empty() {
			continue
		}

		source := uses.graph.modules[file].source
		at := find_name(source, site.start.to_int(), d.name)
		if at >= 0 and at < site.end.to_int() {
			places.append(shown_place(uses.shown[file], place_of(source, at)))
		}
	}

	return places.sorted(compare_place).distinct()
}

// Orders `path:line:column` by path, then line, then column.
fn compare_place(a, b &String) Int {
	left := a.split(":")
	right := b.split(":")
	if left.length() < 3 or right.length() < 3 {
		return a.compare(b)
	}

	by_path := left[0].compare(right[0])
	if by_path != 0 { return by_path }

	by_line := (left[1].parse_int() or 0) - (right[1].parse_int() or 0)
	if by_line != 0 { return by_line }

	return (left[2].parse_int() or 0) - (right[2].parse_int() or 0)
}

// The project symbols of the checked program whose names fit `query`, with `root` the
// directory their paths are shown relative to.
export fn project_matches(
	graph &ProjectGraph, hir &HirModule, model &MapModel, root, query &String
) List[ProjectMatch] {
	var shown = List[String]()
	var found = List[List[Occurrence]]()

	for m in graph.modules {
		shown.append(if m.is_stdlib { "" } else { relative(root, m.path) })
		found.append(if m.is_stdlib { [] } else { occurrences(m.ast, m.source) })
	}

	uses := Uses(found, shown.clone(), graph.clone(), hir.clone())
	var matches = List[ProjectMatch]()

	for m in 0..graph.modules.length().to_int_wrapping() {
		if shown[m].is_empty() { continue }

		source := graph.modules[m].source
		lines := source_lines(source)

		for d in declared_in(graph, m) {
			rank := symbol_name_rank(d.name, query)
			if rank < 0 { continue }

			at := place_of(source, d.at)
			header := if d.kind == "fn" {
				declaration_header(source, d.at)
			} else if d.kind == "const" {
				typed_header(hir, hir.const_types, d)
			} else if d.kind == "type" {
				typed_header(hir, hir.alias_types, d)
			} else {
				""
			}
			effects := if d.kind == "fn" {
				effects_text(
					model, shown[m], source, d.start, place_of(source, d.start).line
				)
			} else {
				""
			}
			matches.append(ProjectMatch(
				d.name.clone(),
				d.kind.clone(),
				shown[m].clone(),
				at.line,
				at.column,
				d.kind_number,
				rank,
				header,
				one_spaced(
					first_sentence(
						declaration_comment_in(
							lines, d.at, at.line
						)
					)
				),
				effects,
				uses_of(uses, d),
			))
		}
	}

	return matches
}
