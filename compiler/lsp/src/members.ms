// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// Hover on a member name (`value.name`): a field reads as its type, a method as the
// declaration that gives it, found from the type of the value in front of the dot.
import (
	read_file from "@std/os/fs.ms",

	declaration_text from "./declaration_text.ms",
	StdIndex, receiver_of from "./std_index.ms",
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	is_struct_ty, struct_idx from "@hir/types.ms",
	Ast, NK_FN_DECL, NK_MEMBER from "@syntax/ast.ms",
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

// The first checked expression written exactly over `start..end`, its type.
fn type_over(hir HirModule, file, start, end UInt32) UInt32? {
	for id in 1..hir.tags.length() {
		span := hir.spans[id]
		if span.file == file and span.start == start and span.end == end {
			return hir.tys[id]
		}
	}

	return null
}

// `List[Int]?` is received by `List`.
fn receiver_name(shown String) String {
	var name = shown.clone()
	while name.ends_with("?") or name.ends_with("!") {
		name = name.slice(0, name.length() - 1).clone()
	}

	open := name.index_of("[")
	if open != null { name = name.slice(0, open).clone() }
	return name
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

	site := std.methods.get(f"{receiver}.{name}")
	if site == null { return null }

	raw := read_file(site.path).wait()
	if raw.is_error() { return null }

	text := raw.get().into_string()
	if text == null { return null }

	return declaration_text(text, parse(0, text), site.name_start)
}

// The hover of the member `hit` of the module `file` of `graph`, checked as `hir`.
export fn member_text(
	graph ProjectGraph,
	hir HirModule,
	std StdIndex,
	file UInt32,
	ast Ast,
	hit MemberHit,
) String? {
	target := ast.span(ast.lhs(hit.node))
	ty := type_over(hir, file, target.start, target.end)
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
