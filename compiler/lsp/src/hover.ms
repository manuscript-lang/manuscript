// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// `textDocument/hover` on a declared value: a parameter reads as its annotation, a
// local as the type the checker gave its initializer.
import (
	declaration_text from "./declaration_text.ms",
	member_at, member_text from "./members.ms",
	json_quote from "./rpc.ms",
	StdIndex, site_declaration from "./std_index.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
	read_fn_param_type_node from "@hir/check_helpers.ms",
	check_project_hir from "@hir/check_project.ms",
	HK_LOCAL_DEF, HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	load_project_overlay from "@project/loader.ms",
	AST_NONE,
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	TK_ARROW,
	TK_EOF,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RBRACKET,
	TK_RPAREN from "@syntax/token.ms",
	declaration_comment from "@tooling/doc_comment.ms",
	OCC_IMPORT,
	OCC_LOCAL,
	OCC_METHOD,
	OCC_PARAM,
	OCC_TOP,
	OCC_TYPE_PARAM,
	Occurrence,
	find_name,
	import_names,
	occurrences from "@tooling/occurrences.ms",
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

// The declaration an imported name comes from, shown as in its own module.
fn import_text(
	path,
	source String,
	overlay Map[String, String],
	ast Ast,
	at Int,
) String? {
	var spec = ""
	var orig = ""

	for item in import_names(ast, source) {
		if item.local_start == at {
			spec = item.spec.clone()
			orig = item.orig.clone()
		}
	}

	if orig.is_empty() { return null }

	loaded := load_project_overlay(path, overlay)
	if loaded.is_error() { return null }

	graph := loaded.get()
	file := graph.path_to_id.get(path)
	if file == null { return null }

	dep := graph.modules[file.to_int()].spec_to_dep.get(spec)
	if dep == null { return null }

	target := graph.modules[dep.to_int()]

	for decl in target.ast.decls {
		if target.ast.tag(
			decl
		) == NK_IMPORT_DECL { continue }
		if target.ast.lhs(decl) == 0 { continue }
		if target.ast.strings.get(
			target.ast.lhs(decl)
		) != orig { continue }

		name_start := find_name(
			target.source,
			target.ast.span(decl).start.to_int(),
			orig,
		)
		if name_start < 0 { continue }

		return declaration_text(target.source, target.ast, name_start)
	}

	return null
}

// The project around `path`, checked with the document as a whole module of it (the
// checker reaches the bodies of bundled modules only from their callers).
type Checked {
	graph ProjectGraph
	hir HirModule
	file UInt32
}

fn checked(path String, overlay Map[String, String]) Checked? {
	loaded := load_project_overlay(path, overlay)
	if loaded.is_error() { return null }

	var graph = loaded.get().clone()
	file := graph.path_to_id.get(path)
	if file == null { return null }

	graph.modules[file.to_int()].is_stdlib = false
	return Checked(graph: graph.clone(), hir: check_project_hir(graph), file: file)
}

// The type of the local declared at `at`, from its definition in the checked project.
fn local_type_text(done Checked, at Int) String? {
	hir := done.hir

	for id in 1..hir.tags.length() {
		if hir.tags[id] != HK_LOCAL_DEF { continue }

		span := hir.spans[id]
		if span.file != done.file or span.start.to_int() > at or span.end.to_int() <= at {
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

fn member_hover(
	path,
	source String,
	overlay Map[String, String],
	ast Ast,
	std StdIndex,
	offset Int,
) String {
	hit := member_at(ast, source, offset)
	if hit == null { return "null" }

	done := checked(path, overlay)
	if done == null { return "null" }

	text := member_text(done.graph, done.hir, std, done.file, ast, hit)
	if text == null { return "null" }

	return (
		"{\"contents\":{\"kind\":\"markdown\",\"value\":"
		+ json_quote(text)
		+ "},\"range\":"
		+ range_json(source, hit.start, hit.end)
		+ "}"
	)
}

// The declaration of a built-in type, which the bundled modules give.
fn std_type_text(std StdIndex, name String) String? {
	site := std.methods.get(f"type {name}")
	if site == null { return null }

	return site_declaration(site)
}

// The `textDocument/hover` result.
export fn hover(
	path,
	source String,
	overlay Map[String, String],
	std StdIndex,
	position Position,
) String {
	offset := offset_at(source, position, true) or 0
	ast := parse(0, source)
	hit := occurrence_at(occurrences(ast, source), offset)
	if hit == null { return member_hover(path, source, overlay, ast, std, offset) }

	var shown String? = null

	if hit.kind == OCC_PARAM {
		shown = param_type_text(ast, source, hit.def_start, hit.name)
	} else if hit.kind == OCC_TYPE_PARAM {
		shown = hit.name.clone()
	} else if hit.kind == OCC_TOP or hit.kind == OCC_METHOD {
		shown = if hit.def_start < 0 {
			std_type_text(std, hit.name)
		} else {
			declaration_text(source, ast, hit.def_start)
		}
		if shown != null { return result_json(source, hit, shown or "") }
	} else if hit.kind == OCC_IMPORT {
		shown = import_text(path, source, overlay, ast, hit.def_start)
		if shown != null { return result_json(source, hit, shown or "") }
	} else if hit.kind == OCC_LOCAL {
		done := checked(path, overlay)
		if done != null { shown = local_type_text(done, hit.def_start) }
	}

	if shown == null { return "null" }

	return result_json(source, hit, f"```manuscript\n{hit.name} {shown or ""}\n```")
}

fn result_json(source String, hit Occurrence, text String) String {
	return (
		"{\"contents\":{\"kind\":\"markdown\",\"value\":"
		+ json_quote(text)
		+ "},\"range\":"
		+ range_json(source, hit.start, hit.end)
		+ "}"
	)
}
