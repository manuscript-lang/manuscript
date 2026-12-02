// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// Hover on a member name (`value.name`): a field reads as its type, a method as the
// declaration that gives it, found from the type of the value in front of the dot.
import (
	declaration_text from "./declaration_text.ms",
	bundled_effects, with_effects from "./effects.ms",
	MethodSite, StdIndex, receiver_of, site_declaration from "./std_index.ms",
	text_of_file from "./workspace.ms",
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	is_nullable_ty, is_struct_ty, nullable_inner, struct_idx from "@hir/types.ms",
	Ast, NK_FN_DECL, NK_IDENT, NK_MEMBER from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
	find_name from "@tooling/occurrences.ms",
)

// A member name the cursor is on: where it is written and the value in front of it.
export type MemberHit {
	node UInt32
	name String
	start, end Int
}

// The member name written at `offset`.
export fn member_at(ast Ast, source String, offset Int) MemberHit? {
	for id in 1..ast.tags.length() {
		node := id.to_uint32() or 0
		if ast.tag(node) != NK_MEMBER { continue }

		span := ast.span(node)
		name := ast.strings.get(ast.rhs(node)).clone()
		var at = -1
		var from = ast.span(ast.lhs(node)).start.to_int()
		limit := span.end.to_int()

		while true {
			found := find_name(source, from, name)
			if found < 0 or found >= limit { break }

			at = found
			from = found + 1
		}

		if at < 0 or offset < at or offset > at + name.length() { continue }

		return MemberHit(
			node: node,
			name: name.clone(),
			start: at,
			end: at + name.length(),
		)
	}

	return null
}

// The type of `self` in the method around bytes `a..b`: its first parameter.
export fn receiver_type_at(hir HirModule, file UInt32, a, b Int) UInt32? {
	var best UInt32? = null
	var width = 0

	for func in hir.funcs {
		span := func.span
		if span.file != file or span.start.to_int() > a or span.end.to_int() < b { continue }
		if func.param_names.is_empty() or func.param_names[0] != "self" { continue }

		size := span.end.to_int() - span.start.to_int()

		if best == null or size < width {
			best = func.param_types[0]
			width = size
		}
	}

	return best
}

// The first checked expression written exactly over `start..end`, its type.
export fn type_over(hir HirModule, file, start, end UInt32) UInt32? {
	for id in 1..hir.tags.length() {
		span := hir.spans[id]
		if span.file == file and span.start == start and span.end == end {
			return hir.tys[id]
		}
	}

	return null
}

// The type of the value written over `start..end` that a member is taken from: a
// nullable value has been tested by then, so it is the type inside.
export fn receiver_type(hir HirModule, file, start, end UInt32) UInt32? {
	ty := type_over(hir, file, start, end)
	if ty == null { return null }

	return if is_nullable_ty(ty) { nullable_inner(ty) } else { ty }
}

// `List[Int]?` is received by `List`, and `Int!` by `Result`.
export fn receiver_name(shown String) String {
	var name = shown.clone()
	while name.ends_with("?") {
		name = name.slice(0, name.length() - 1).clone()
	}
	if name.ends_with("!") { return "Result" }

	open := name.index_of("[")
	if open != null { name = name.slice(0, open).clone() }
	return name
}

// The declaration of a bundled method, with the effects of one the standard library
// writes in Manuscript.
fn bundled_method(site MethodSite, receiver String) String? {
	shown := site_declaration(site, receiver)
	if shown == null or site.operation { return shown }

	text := text_of_file([], site.path)
	if text == null { return shown }

	return with_effects(shown, bundled_effects(text, parse(0, text), site.name_start))
}

// The declaration of method `receiver.name` in a module of the project or in the
// bundled modules.
fn method_text(graph ProjectGraph, std StdIndex, receiver, name String) String? {
	for module in graph.modules {
		for decl in module.ast.decls {
			if module.ast.tag(
				decl
			) != NK_FN_DECL { continue }
			if module.ast.strings.get(
				module.ast.lhs(decl)
			) != name { continue }
			if receiver_of(module.ast, decl) != receiver { continue }

			at := find_name(module.source, module.ast.span(decl).start.to_int(), name)
			if at >= 0 { return declaration_text(module.source, module.ast, at) }
		}
	}

	exact := std.methods.get(f"{receiver}.{name}")
	if exact != null { return bundled_method(exact, receiver) }

	any := std.methods.get(f"*.{name}")
	if any != null { return bundled_method(any, receiver) }

	// The checker gives `BytesBuilder` the type of `Bytes` (issue 7683); remove this
	// fallback once it keeps them apart.
	builder := std.methods.get(f"BytesBuilder.{name}")
	if receiver != "Bytes" or builder == null { return null }

	return site_declaration(builder, "BytesBuilder")
}

// The hover of the member `hit` of the module `file` of `graph`, checked as `hir`.
// The type of the value in front of the member `hit`.
export fn member_receiver(hir HirModule, file UInt32, ast Ast, hit MemberHit) UInt32? {
	target := ast.span(ast.lhs(hit.node))
	found := receiver_type(hir, file, target.start, target.end)
	if found != null { return found }

	// An assignment target has no checked expression of its own over `self`.
	owner := ast.lhs(hit.node)
	if ast.tag(owner) != NK_IDENT or ast.strings.get(ast.lhs(owner)) != "self" {
		return null
	}

	return receiver_type_at(hir, file, target.start.to_int(), target.end.to_int())
}

export fn member_text(
	graph ProjectGraph,
	hir HirModule,
	std StdIndex,
	file UInt32,
	ast Ast,
	hit MemberHit,
) String? {
	ty := member_receiver(hir, file, ast, hit)
	if ty == null { return null }

	receiver := receiver_name(type_show(hir, ty))

	if is_struct_ty(ty) {
		item := hir.structs[struct_idx(ty)]
		for i in 0..item.field_names.length() {
			if item.field_names[i] == hit.name {
				return f"```manuscript\n{hit.name} {type_show(hir, item.field_types[i])}\n```"
			}
		}
	}

	return method_text(graph, std, receiver, hit.name)
}
