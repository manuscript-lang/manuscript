// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// `textDocument/hover` on a declared value: a parameter reads as its annotation, a
// local as the type the checker gave its initializer.
import (
	read_file from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",

	constant_declaration, declaration_text, replace_word from "./declaration_text.ms",
	bundled_effects, effects_block, with_effects from "./effects.ms",
	enclosing_type, expression_hover from "./expression_hover.ms",
	MemberHit,
	member_at,
	member_receiver,
	member_text,
	receiver_name from "./members.ms",
	hover_result from "./protocol.ms",
	StdIndex, site_declaration from "./std_index.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
	text_of_file from "./workspace.ms",
	read_fn_param_type_node, read_fn_ret_node from "@hir/check_helpers.ms",
	check_project_hir_focus from "@hir/check_project.ms",
	HK_FOR_LIST, HK_FOR_RANGE, HK_LOCAL_DEF, HK_MATCH, HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	load_project_overlay from "@project/loader.ms",
	AST_NONE,
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	TK_IDENT from "@syntax/token.ms",
	declaration_comment from "@tooling/doc_comment.ms",
	children from "@tooling/lint_walk.ms",
	OCC_CASE,
	OCC_FIELD,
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

// How many times `byte` is in `text`.
fn count_of(text String, byte UInt8) Int {
	var n = 0
	for b in text.to_bytes().values() {
		if b == byte { n += 1 }
	}
	return n
}

// The text of the type written at `node`. The parser measures a type's span once the
// cursor has moved on, so it can take in the `)`, `,`, `=` or `{` after it (see
// manuscript-lang/manuscript#7598): those are cut when no bracket opened inside the
// type is closed by them.
export fn node_text(ast Ast, source String, node UInt32) String {
	t := ast.span(node)
	var text = source.slice(t.start.to_int(), t.end.to_int()).trim().clone()

	while not text.is_empty() {
		last := text.slice(text.length() - 1, text.length())
		extra := (
			last == ","
			or last == "{"
			or last == "="
			or (last == ")" and count_of(text, 40) < count_of(text, 41))
			or (last == "]" and count_of(text, 91) < count_of(text, 93))
		)
		if not extra { break }

		text = text.slice(0, text.length() - 1).trim().clone()
	}

	return text
}

// The innermost function declaration around `at` inside `node`, or `AST_NONE`.
fn function_around(ast Ast, node UInt32, at Int) UInt32 {
	if node == AST_NONE { return AST_NONE }

	span := ast.span(node)
	if at < span.start.to_int() or at >= span.end.to_int() { return AST_NONE }

	for child in children(ast, node) {
		inner := function_around(ast, child, at)
		if inner != AST_NONE { return inner }
	}

	return if ast.tag(node) == NK_FN_DECL { node } else { AST_NONE }
}

// `fn(P, Q) R` for the function `decl` declares.
fn signature_text(ast Ast, source String, decl UInt32) String? {
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 2].to_int()
	var params = List[String]()

	for i in 0..count {
		node := read_fn_param_type_node(ast, ex, count, i)
		if node == AST_NONE { return null }

		params.append(node_text(ast, source, node))
	}

	ret := read_fn_ret_node(ast, ex, count)
	shown := if ret == AST_NONE { "Void" } else { node_text(ast, source, ret) }
	return f"fn({params.join(", ")}) {shown}"
}

// `fn(P, Q) R` for the function declared in a block with its name at `at`.
fn local_fn_text(ast Ast, source String, at Int, name String) String? {
	for top in ast.decls {
		decl := function_around(ast, top, at)
		if decl == AST_NONE or ast.strings.get(
			ast.lhs(decl)
		) != name { continue }

		return signature_text(ast, source, decl)
	}

	return null
}

// The annotation of parameter `name` of the function declared around `at`.
export fn param_type_text(ast Ast, source String, at Int, name String) String? {
	for top in ast.decls {
		decl := function_around(ast, top, at)
		if decl == AST_NONE { continue }

		ex := ast.rhs(decl).to_int()
		count := ast.extra[ex + 2].to_int()

		for i in 0..count {
			if ast.strings.get(
				ast.extra[ex + 3 + i * 2]
			) != name { continue }

			node := read_fn_param_type_node(ast, ex, count, i)
			if node == AST_NONE { return null }

			return node_text(ast, source, node)
		}
	}

	return null
}

// The type of the payload field `name` of a case of enum `decl`, written at `at`: the
// first field of that name whose type follows it.
fn payload_type(ast Ast, source String, decl UInt32, at Int, name String) String {
	ex := ast.rhs(decl).to_int()
	var cursor = ex + 2
	var best = ""
	var best_start = -1

	for _case in 0..ast.extra[ex + 1].to_int() {
		fields := ast.extra[cursor + 1].to_int()

		for k in 0..fields {
			node := ast.extra[cursor + 3 + k * 2]
			if (
				node == AST_NONE
				or ast.strings.get(
					ast.extra[cursor + 2 + k * 2]
				) != name
			) {
				continue
			}

			start := ast.span(node).start.to_int()
			if start < at or (best_start >= 0 and start >= best_start) { continue }

			best = node_text(ast, source, node)
			best_start = start
		}

		cursor += 2 + fields * 2
	}

	return best
}

// The hover of the field or enum case declared at `at`: `name Type` or `Case Enum`,
// with the comment above it.
export fn member_declaration_text(
	source String,
	ast Ast,
	at Int,
	name String,
	is_case Bool,
) String? {
	for decl in ast.decls {
		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		tag := ast.tag(decl)
		if tag != NK_TYPE_DECL and tag != NK_ENUM_DECL { continue }

		var shown = ""

		if is_case {
			shown = ast.strings.get(ast.lhs(decl)).clone()
		} else {
			ex := ast.rhs(decl).to_int()

			if tag == NK_ENUM_DECL {
				shown = payload_type(ast, source, decl, at, name)
			} else {
				for i in 0..ast.extra[ex + 1].to_int() {
					if ast.strings.get(
						ast.extra[ex + 2 + i * 3]
					) != name { continue }

					node := ast.extra[ex + 3 + i * 3]
					if node == AST_NONE { return null }

					shown = node_text(ast, source, node)
				}
			}
		}

		if shown.is_empty() { return null }

		line := position_at(source, line_starts(source), at).line + 1
		docs := declaration_comment(source, at, line)
		text := f"```manuscript\n{name} {shown}\n```"
		return if docs.is_empty() { text } else { f"{text}\n\n{docs}" }
	}

	return null
}

// Where an imported name is declared: the module it comes from and its name there.
export type ImportTarget {
	path, source String
	ast Ast
	at Int
	decl UInt32
}

export fn import_target(
	path,
	source String,
	overlay Map[String, String],
	ast Ast,
	at Int,
) ImportTarget? {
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

		return ImportTarget(
			path: target.path.clone(),
			source: target.source.clone(),
			ast: target.ast.clone(),
			at: name_start,
			decl: decl,
		)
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
	target := import_target(path, source, overlay, ast, at)
	if target == null { return null }

	done := checked(path, overlay)
	text := declaration_text(target.source, target.ast, target.at)

	if text == null {
		// A constant: shown as its name and type, the type read in its own module.
		var owner Checked? = null

		if done != null {
			module := done.graph.path_to_id.get(target.path)
			if module != null {
				owner = Checked(
					graph: done.graph.clone(),
					hir: done.hir.clone(),
					file: module,
				)
			}
		}

		found := constant_text(owner, target.source, target.ast, target.at)
		if found == null { return null }

		return constant_declaration(target.source, target.ast, target.at, found)
	}

	if done == null { return text }

	block := effects_block(
		done.graph,
		done.hir,
		dirname(path),
		target.path,
		target.source,
		target.ast,
		target.at,
	)
	return with_effects(text, block)
}

// The project around `path`, checked. A bundled module opened on its own has all its
// bodies checked: the checker reaches those of bundled modules only from their callers.
export type Checked {
	graph ProjectGraph
	hir HirModule
	file UInt32
}

export fn checked(path String, overlay Map[String, String]) Checked? {
	loaded := load_project_overlay(path, overlay)
	if loaded.is_error() { return null }

	graph := loaded.get().clone()
	file := graph.path_to_id.get(path)
	if file == null { return null }

	hir := check_project_hir_focus(
		graph,
		graph.modules[file.to_int()].is_stdlib,
		file.to_int(),
	)
	return Checked(graph: graph.clone(), hir: hir, file: file)
}

// The type of lambda parameter `name` written at `at`. The checker inlines a lambda
// into the function around it, so its parameter is one of that function's locals; with
// several locals of the name, the type is shown only when they all agree.
fn lambda_param_text(done Checked, at Int, name String) String? {
	hir := done.hir
	var found String? = null

	for func in hir.funcs {
		if (
			func.span.file != done.file
			or func.span.start.to_int() > at
			or func.span.end.to_int() <= at
		) {
			continue
		}

		for i in 0..func.local_names.length() {
			if func.local_names[i] != name { continue }

			shown := type_show(hir, func.local_types[i])
			if found != null and found != shown { return null }

			found = shown
		}
	}

	return found
}

// The type of the variable of the `for` statement written at `at`, from the locals of
// the function around it.
fn loop_type_text(done Checked, at Int) String? {
	hir := done.hir
	var best = 0

	for id in 1..hir.tags.length() {
		if hir.tags[id] != HK_FOR_RANGE and hir.tags[id] != HK_FOR_LIST { continue }

		span := hir.spans[id]
		if span.file != done.file or span.start.to_int() > at or span.end.to_int() <= at {
			continue
		}

		if best == 0 or span.start > hir.spans[best].start { best = id }
	}

	if best == 0 { return null }

	span := hir.spans[best]

	for func in hir.funcs {
		inside := (
			func.span.file == span.file
			and func.span.start <= span.start
			and func.span.end >= span.end
		)
		local := hir.a[best].to_int()
		if inside and local < func.local_types.length() {
			return type_show(hir, func.local_types[local])
		}
	}

	return null
}

// The type of the name `name` bound by a pattern of a `match` written at `at`
// (`Circle(radius) => ...`): the arm whose body follows it.
fn pattern_type_text(done Checked, at Int, name String) String? {
	hir := done.hir
	var found String? = null
	var nearest = -1

	for id in 1..hir.tags.length() {
		if hir.tags[id] != HK_MATCH { continue }

		span := hir.spans[id]
		if span.file != done.file or span.start.to_int() > at or span.end.to_int() <= at {
			continue
		}

		var cursor = hir.b[id].to_int()
		arms := hir.extra[cursor].to_int()
		cursor += 1

		for _arm in 0..arms {
			count := hir.extra[cursor + 2].to_int()
			body := hir.extra[cursor + 3 + count * 2].to_int()
			start := hir.spans[body].start.to_int()

			for k in 0..count {
				lid := hir.extra[cursor + 3 + k * 2].to_int()

				for func in hir.funcs {
					inside := (
						func.span.file == span.file
						and func.span.start <= span.start
						and func.span.end >= span.end
					)
					if not inside or lid >= func.local_names.length() { continue }
					if func.local_names[lid] != name { continue }

					if start > at and (nearest < 0 or start < nearest) {
						found = type_show(hir, func.local_types[lid])
						nearest = start
					}
				}
			}

			cursor += 4 + count * 2
		}
	}

	return found
}

// The type of the local declared at `at`, from its definition in the checked project. A
// generic's method may be checked once per instance, some leaving a type unbound; the
// first instance that made the type out gives it.
fn local_type_text(done Checked, at Int) String? {
	hir := done.hir

	for id in 1..hir.tags.length() {
		if hir.tags[id] != HK_LOCAL_DEF { continue }

		span := hir.spans[id]
		if span.file != done.file or span.start.to_int() > at or span.end.to_int() <= at {
			continue
		}

		shown := type_show(hir, hir.tys[hir.b[id].to_int()])
		if not shown.contains("<error>") { return shown }
	}

	return null
}

// The type shown for a parameter or local: its annotation, else what the checker gave
// it.
export fn binding_type(done Checked?, ast Ast, source String, hit Occurrence) String? {
	if hit.kind == OCC_PARAM {
		shown := param_type_text(ast, source, hit.def_start, hit.name)
		if shown != null or done == null { return shown }

		return lambda_param_text(done, hit.def_start, hit.name)
	}

	if done == null { return null }

	declared := local_fn_text(ast, source, hit.def_start, hit.name)
	if declared != null { return declared }

	matched := pattern_type_text(done, hit.def_start, hit.name)
	if matched != null { return matched }

	shown := local_type_text(done, hit.def_start)
	if shown != null { return shown }

	return loop_type_text(done, hit.def_start)
}

fn occurrence_at(found List[Occurrence], offset Int) Occurrence? {
	for item in found {
		if item.start <= offset and offset <= item.end { return item.clone() }
	}
	return null
}

// A bound's name; the parser measures it up to the `&` that follows (#7598).
fn bound_name(text String) String {
	if not text.ends_with("&") { return text.clone() }
	return text.slice(0, text.length() - 1).trim().clone()
}

// The bounds written for each type parameter of the declaration around `at`.
fn bounds_around(ast Ast, source String, at Int) Map[String, List[String]] {
	var found = Map[String, List[String]]()

	for decl in ast.decls {
		span := ast.span(decl)
		if at < span.start.to_int() or at >= span.end.to_int() { continue }

		for info in ast.type_param_info(decl) {
			found[info.name.clone()] = info.bounds.map(
				b => bound_name(node_text(ast, source, b))
			)
		}
	}

	return found
}

// The method `hit` of a type variable, as `name fn(P) R` of the interface that bounds
// it.
fn bound_text(
	done Checked,
	std StdIndex,
	ast Ast,
	source String,
	hit MemberHit,
) String? {
	ty := member_receiver(done.hir, done.file, ast, hit)
	if ty == null { return null }

	shown := receiver_name(type_show(done.hir, ty))
	bounds := bounds_around(ast, source, hit.start).get(shown)
	if bounds == null { return null }

	for bound in bounds {
		site := std.methods.get(f"{bound}.{hit.name}")
		if site == null { continue }

		text := text_of_file([], site.path)
		if text == null { continue }

		found := interface_signature(text, bound, hit.name)
		if found != null {
			return f"```manuscript\n{hit.name} {replace_word(found, "Self", shown)}\n```"
		}
	}

	return null
}

// `fn(P) R` of member `name` of the interface `bound` declared in `text`.
fn interface_signature(text, bound, name String) String? {
	ast := parse(0, text)

	for decl in ast.decls {
		if ast.tag(decl) != NK_INTERFACE_DECL or ast.strings.get(
			ast.lhs(decl)
		) != bound { continue }

		iex := ast.rhs(decl).to_int()

		for k in 0..ast.extra[iex + 1].to_int() {
			member := ast.extra[iex + 2 + k]
			if ast.strings.get(ast.lhs(member)) == name {
				return signature_text(ast, text, member)
			}
		}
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

	text := (
		member_text(done.graph, done.hir, std, done.file, ast, hit)
		or bound_text(done, std, ast, source, hit)
	)
	if text == null { return "null" }

	return hover_result(source, hit.start, hit.end, text)
}

// The declaration of a built-in type or prelude function, which the bundled modules
// give.
fn std_type_text(std StdIndex, name String) String? {
	site := std.methods.get(f"type {name}")
	if site != null { return site_declaration(site, name) }

	function := std.methods.get(f"fn {name}")
	if function == null { return null }

	text := site_declaration(function, name)
	if text == null { return null }

	source := read_file(function.path).wait().get().into_string() or ""
	return with_effects(
		text,
		bundled_effects(source, parse(0, source), function.name_start),
	)
}

// The `name Type` of the top-level constant whose name starts at `at`: its annotation,
// else the type of its checked initialiser (a plain integer constant is an `Int`).
fn constant_text(done Checked?, source String, ast Ast, at Int) String? {
	for decl in ast.decls {
		span := ast.span(decl)
		if ast.tag(
			decl
		) != NK_CONST_DECL or at < span.start.to_int() { continue }
		if at >= span.end.to_int() { continue }

		name := ast.strings.get(ast.lhs(decl)).clone()
		ex := ast.rhs(decl).to_int()
		annotation := ast.extra[ex + 1]
		if annotation != 0 { return f"{name} {node_text(ast, source, annotation)}" }

		init := ast.span(ast.extra[ex + 2])
		if done == null { return f"{name} Int" }

		ty := enclosing_type(
			done.hir,
			done.file,
			init.start.to_int(),
			init.end.to_int() - 1,
		)
		if ty == null { return f"{name} Int" }

		return f"{name} {type_show(done.hir, ty)}"
	}

	return null
}

// The declaration at `at` of this document, with the effects of a function.
fn own_text(path, source String, overlay Map[String, String], ast Ast, at Int) String? {
	text := declaration_text(source, ast, at)

	if text == null {
		found := constant_text(checked(path, overlay), source, ast, at)
		if found == null { return null }

		return constant_declaration(source, ast, at, found)
	}

	done := checked(path, overlay)
	if done == null { return text }

	return with_effects(
		text,
		effects_block(
			done.graph,
			done.hir,
			dirname(path),
			path,
			source,
			ast,
			at,
		),
	)
}

// A function every program loads (`print`), called without a declaration of its own.
fn prelude_hover(source String, std StdIndex, offset Int) String {
	tokens := lex(0, source).tokens

	for i in 0..tokens.kinds.length() {
		a := tokens.starts[i].to_int()
		b := tokens.ends[i].to_int()
		if tokens.kinds[i] != TK_IDENT or offset < a or offset > b { continue }
		if a > 0 and source.view_bytes()[a - 1] == 46 { return "null" }

		text := std_type_text(std, source.slice(a, b))
		if text == null { return "null" }

		return hover_result(source, a, b, text)
	}

	return "null"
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

	if hit == null {
		member := member_hover(path, source, overlay, ast, std, offset)
		if member != "null" { return member }

		prelude := prelude_hover(source, std, offset)
		if prelude != "null" { return prelude }

		done := checked(path, overlay)
		if done == null { return "null" }

		return expression_hover(done.hir, done.file, ast, source, offset) or "null"
	}

	var shown String? = null

	if hit.kind == OCC_PARAM or hit.kind == OCC_LOCAL {
		var done Checked? = null
		annotated := (
			hit.kind == OCC_PARAM
			and param_type_text(
				ast,
				source,
				hit.def_start,
				hit.name,
			) != null
		)
		if not annotated { done = checked(path, overlay) }
		shown = binding_type(done, ast, source, hit)
	} else if hit.kind == OCC_FIELD or hit.kind == OCC_CASE {
		shown = member_declaration_text(
			source,
			ast,
			hit.def_start,
			hit.name,
			hit.kind == OCC_CASE,
		)
		if shown != null { return result_json(source, hit, shown or "") }
	} else if hit.kind == OCC_TYPE_PARAM {
		shown = hit.name.clone()
	} else if hit.kind == OCC_TOP or hit.kind == OCC_METHOD {
		shown = if hit.def_start < 0 {
			std_type_text(std, hit.name)
		} else {
			own_text(path, source, overlay, ast, hit.def_start)
		}
		if shown != null { return result_json(source, hit, shown or "") }
	} else if hit.kind == OCC_IMPORT {
		shown = import_text(path, source, overlay, ast, hit.def_start)
		if shown != null { return result_json(source, hit, shown or "") }
	}

	// A type the checker could not make out is not shown.
	if shown == null or (shown or "").contains(
		"<error>"
	) { return "null" }

	return result_json(source, hit, f"```manuscript\n{hit.name} {shown or ""}\n```")
}

fn result_json(source String, hit Occurrence, text String) String {
	return hover_result(source, hit.start, hit.end, text)
}
