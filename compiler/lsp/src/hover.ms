// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// `textDocument/hover` on a declared value: a parameter reads as its annotation, a
// local as the type the checker gave its initializer.
import (
	json_quote from "./rpc.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
	read_fn_param_type_node from "@hir/check_helpers.ms",
	check_project_hir from "@hir/check_project.ms",
	HK_LOCAL_DEF from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	load_project_overlay from "@project/loader.ms",
	AST_NONE, Ast, NK_FN_DECL from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	OCC_LOCAL, OCC_PARAM, Occurrence, occurrences from "@tooling/occurrences.ms",
)

// Where the type written at `start` ends. A type node's span runs to the end of the
// token after the type (the parser measures it once the cursor has moved on), so the
// type ends at the last token before that one. Workaround for the span:
// manuscript-lang/manuscript#7598.
fn type_end(source String, start, span_end Int) Int {
	tokens := lex(0, source).tokens
	var end = start

	for i in 0..tokens.kinds.length() {
		a := tokens.starts[i].to_int()
		b := tokens.ends[i].to_int()
		if a >= start and b < span_end { end = b }
	}

	return end
}

// The annotation of parameter `name` of the function declared around `at`.
fn param_type_text(ast Ast, source String, at Int, name String) String? {
	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		ex := ast.rhs(decl).to_int()
		count := ast.extra[ex + 2].to_int()

		for i in 0..count {
			if ast.strings.get(
				ast.extra[ex + 3 + i * 2]
			) != name { continue }

			node := read_fn_param_type_node(ast, ex, count, i)
			if node == AST_NONE { return null }

			t := ast.span(node)
			return source.slice(
				t.start.to_int(),
				type_end(source, t.start.to_int(), t.end.to_int()),
			)
		}
	}

	return null
}

// The type of the local declared at `at`, from its definition in the checked project.
fn local_type_text(path String, overlay Map[String, String], at Int) String? {
	loaded := load_project_overlay(path, overlay)
	if loaded.is_error() { return null }

	graph := loaded.get()
	file := graph.path_to_id.get(path)
	if file == null { return null }

	hir := check_project_hir(graph)

	for id in 1..hir.tags.length() {
		if hir.tags[id] != HK_LOCAL_DEF { continue }

		span := hir.spans[id]
		if span.file != file or span.start.to_int() > at or span.end.to_int() <= at {
			continue
		}

		return type_show(hir, hir.tys[hir.b[id].to_int()])
	}

	return null
}

fn range_json(source String, a, b Int) String {
	starts := line_starts(source)
	from := position_at(source, starts, a)
	to := position_at(source, starts, b)
	return (
		"{\"start\":{\"line\":"
		+ f"{from.line}"
		+ ",\"character\":"
		+ f"{from.character}"
		+ "},\"end\":{\"line\":"
		+ f"{to.line}"
		+ ",\"character\":"
		+ f"{to.character}"
		+ "}}"
	)
}

fn occurrence_at(found List[Occurrence], offset Int) Occurrence? {
	for item in found {
		if item.start <= offset and offset <= item.end { return item.clone() }
	}
	return null
}

// The `textDocument/hover` result.
export fn hover(
	path,
	source String,
	overlay Map[String, String],
	position Position,
) String {
	offset := offset_at(source, position, true) or 0
	ast := parse(0, source)
	hit := occurrence_at(occurrences(ast, source), offset)
	if hit == null { return "null" }

	var shown String? = null

	if hit.kind == OCC_PARAM {
		shown = param_type_text(ast, source, hit.def_start, hit.name)
	} else if hit.kind == OCC_LOCAL {
		shown = local_type_text(path, overlay, hit.def_start)
	}

	if shown == null { return "null" }

	text := f"```manuscript\n{hit.name} {shown or ""}\n```"
	return (
		"{\"contents\":{\"kind\":\"markdown\",\"value\":"
		+ json_quote(text)
		+ "},\"range\":"
		+ range_json(source, hit.start, hit.end)
		+ "}"
	)
}
