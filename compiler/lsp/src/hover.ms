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
	AST_NONE,
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL from "@syntax/ast.ms",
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
	OCC_PARAM,
	OCC_TOP,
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

// Where the header of a function declared at `start` ends: before its body or, with
// none, at the end of its line.
fn header_end(source String, start Int) Int {
	tokens := lex(0, source).tokens
	var depth = 0

	for i in 0..tokens.kinds.length() {
		if tokens.starts[i].to_int() < start { continue }

		kind := tokens.kinds[i]
		if kind == TK_LPAREN or kind == TK_LBRACKET { depth += 1 }
		if kind == TK_RPAREN or kind == TK_RBRACKET { depth -= 1 }
		if depth > 0 { continue }
		if kind == TK_LBRACE or kind == TK_ARROW or kind == TK_NEWLINE or kind == TK_EOF {
			return tokens.starts[i].to_int()
		}
	}

	return source.length()
}

// The text of a type's hover: its keyword and name, with the type parameters that
// follow the name.
fn type_header(source String, ast Ast, decl UInt32, name_start Int) String {
	tag := ast.tag(decl)
	keyword := if tag == NK_ENUM_DECL {
		"enum"
	} else if tag == NK_INTERFACE_DECL {
		"interface"
	} else {
		"type"
	}
	var end = name_start + ast.strings.get(ast.lhs(decl)).length()

	if source.slice(end, end + 1) == "[" {
		close := end + (source.slice(end, source.length()).index_of("]") or 0)
		end = close + 1
	}

	return f"{keyword} {source.slice(name_start, end)}"
}

// The hover of the top-level declaration whose name starts at `at`: its header and the
// comment above it.
fn declaration_text(source String, ast Ast, at Int) String? {
	for decl in ast.decls {
		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		tag := ast.tag(decl)
		var start = span.start.to_int()
		if start >= 7 and source.slice(start - 7, start) == "export " {
			start -= 7
		}

		var header = ""

		if tag == NK_FN_DECL {
			header = source.slice(start, header_end(source, start)).trim().clone()
		} else if tag == NK_CONST_DECL {
			return null
		} else {
			header = type_header(source, ast, decl, at)
		}

		starts := line_starts(source)
		line := position_at(source, starts, start).line + 1
		docs := declaration_comment(source, start, line)
		text := f"```manuscript\n{header}\n```"
		return if docs.is_empty() { text } else { f"{text}\n\n{docs}" }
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

// The type of the local declared at `at`, from its definition in the checked project.
fn local_type_text(path String, overlay Map[String, String], at Int) String? {
	loaded := load_project_overlay(path, overlay)
	if loaded.is_error() { return null }

	var graph = loaded.get().clone()
	file := graph.path_to_id.get(path)
	if file == null { return null }

	// A bundled module opened on its own is checked whole, as a module of the project
	// (the checker reaches the bodies of bundled modules only from their callers).
	graph.modules[file.to_int()].is_stdlib = false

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
	} else if hit.kind == OCC_TOP {
		shown = declaration_text(source, ast, hit.def_start)
		if shown != null { return result_json(source, hit, shown or "") }
	} else if hit.kind == OCC_IMPORT {
		shown = import_text(path, source, overlay, ast, hit.def_start)
		if shown != null { return result_json(source, hit, shown or "") }
	} else if hit.kind == OCC_LOCAL {
		shown = local_type_text(path, overlay, hit.def_start)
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
