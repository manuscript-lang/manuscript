// The checked type of each identifier of the project's sources, for the interactive
// page (src/tooling/occurrence.c `ms_occurrence_type_hints`).
import (
	Bytes from "@std/bytes.ms",

	TypeIndex, decl_at, type_at, type_indexes from "./lint_types.ms",
	TypeHint from "./map_html.ms",
	Occurrence, find_name, occurrences from "./occurrences.ms",
	HirFunc, HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	Ast, NK_FN_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// A function's type as the checker shows it: `fn(move Int) Int`, a method's without its
// receiver.
fn signature(hir HirModule, func HirFunc, method Bool) String {
	var params = List[String]()

	for at in (if method { 1 } else { 0 })..func.param_types.length() {
		mode := if at < func.param_modes.length() { func.param_modes[at] } else { 0 }
		var text = ""
		if mode == 2 { text += "hold " }
		if mode == 1 { text += "move " }
		if at < func.param_is_var.length() and func.param_is_var[at] { text += "var " }
		params.append(text + type_show(hir, func.param_types[at]))
	}

	ret := if func.ret_borrow { "&" } else { "" }
	return f"fn({params.join(", ")}) {ret}{type_show(hir, func.ret_type)}"
}

// The type of each function the module declares, by where its name is written.
fn declared_signatures(
	hir HirModule,
	index TypeIndex,
	ast Ast,
	source String,
) Map[Int, String] {
	var out = Map[Int, String]()

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		site := ast.span(decl)
		id := decl_at(index, site.start, site.end)
		if id == null { continue }

		ex := ast.rhs(decl).to_int()
		at := ex + 4 + ast.extra[ex + 2].to_int() * 2
		receiver := if at < ast.extra.length() { ast.extra[at] } else { 0 }
		name := ast.strings.get(ast.lhs(decl)).clone()
		var from = site.start.to_int()

		if receiver != 0 {
			held := find_name(source, from, ast.strings.get(receiver).clone())
			if held < 0 { continue }

			from = held + ast.strings.get(receiver).view_bytes().length()
		}

		named := find_name(source, from, name)
		if named < 0 { continue }

		out[named] = signature(hir, hir.funcs[id.to_int()], receiver != 0)
	}

	return out
}

// The length in UTF-16 units of the UTF-8 text in `bytes[from, to)`.
fn utf16_length(bytes Bytes, from, to Int) Int {
	var units = 0

	for at in from..to {
		b := bytes.get(at).to_int()
		if b >= 128 and b < 192 { continue }

		units += if b >= 240 { 2 } else { 1 }
	}

	return units
}

fn module_hints(
	index TypeIndex,
	declared Map[Int, String],
	source,
	shown String,
	found List[Occurrence],
) List[TypeHint] {
	bytes := source.view_bytes()
	var out = List[TypeHint]()
	var line = 0
	var line_start = 0
	var cursor = 0

	for entry in found {
		ty := type_at(
			index,
			(entry.start.to_uint32() or 0),
			(entry.end.to_uint32() or 0),
		)
		var shown_type = ty.clone()
		if shown_type.is_empty() {
			shown_type = (declared.get(entry.def_start) or "").clone()
		}
		if shown_type.is_empty() { continue }

		if entry.start < cursor {
			line = 0
			line_start = 0
			cursor = 0
		}

		while cursor < entry.start and cursor < bytes.length() {
			if bytes.get(cursor) == 10 {
				line += 1
				line_start = cursor + 1
			}

			cursor += 1
		}

		out.append(
			TypeHint(
				shown.clone(),
				shown_type,
				line,
				utf16_length(bytes, line_start, entry.start),
				utf16_length(bytes, entry.start, entry.end),
			)
		)
	}

	return out
}

// The hints of the modules of `graph` under `root`, `paths` giving each module's shown
// path (empty for the standard library).
export fn map_hints(
	graph ProjectGraph,
	hir HirModule,
	paths List[String],
) List[TypeHint] {
	indexes := type_indexes(hir)
	var out = List[TypeHint]()

	for m in graph.modules {
		at := m.id.to_int()
		if m.is_stdlib or paths[at].is_empty() or at >= indexes.length() { continue }

		out.extend(
			module_hints(
				indexes[at],
				declared_signatures(hir, indexes[at], m.ast, m.source),
				m.source,
				paths[at],
				occurrences(m.ast, m.source),
			)
		)
	}

	return out
}
