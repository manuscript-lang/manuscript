// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// Go to definition on a member name (`value.name`): the field, method or enum case that
// the type of the value in front of the dot declares, in any module of the project.
import (
	Checked, checked from "./hover.ms",
	member_at, receiver_name, type_over from "./members.ms",
	json_quote from "./rpc.ms",
	receiver_of from "./std_index.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
	Open, uri_of_file from "./workspace.ms",
	type_show from "@hir/type_show.ms",
	is_struct_ty, struct_idx from "@hir/types.ms",
	NK_ENUM_DECL, NK_FN_DECL, NK_IDENT, NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	OCC_CASE, OCC_FIELD, find_name, occurrences from "@tooling/occurrences.ms",
)

// Where a member is declared.
export type MemberSite {
	path, text String
	start Int
}

// The type declared as `owner` whose member `name` has kind `kind`, among the modules
// of the checked project.
fn data_member(done Checked, owner, name String, tag, kind UInt8) MemberSite? {
	for module in done.graph.modules {
		for decl in module.ast.decls {
			if module.ast.tag(decl) != tag { continue }
			if module.ast.strings.get(
				module.ast.lhs(decl)
			) != owner { continue }

			span := module.ast.span(decl)

			for item in occurrences(module.ast, module.source) {
				inside := (
					item.start >= span.start.to_int()
					and item.start < span.end.to_int()
				)
				if inside and item.kind == kind and item.name == name {
					return MemberSite(
						path: module.path.clone(),
						text: module.source.clone(),
						start: item.start,
					)
				}
			}
		}
	}

	return null
}

// The method `receiver.name` declared in a module of the project.
fn method_site(done Checked, receiver, name String) MemberSite? {
	for module in done.graph.modules {
		if module.is_stdlib { continue }

		for decl in module.ast.decls {
			if module.ast.tag(
				decl
			) != NK_FN_DECL { continue }
			if module.ast.strings.get(
				module.ast.lhs(decl)
			) != name { continue }
			if receiver_of(module.ast, decl) != receiver { continue }

			at := find_name(module.source, module.ast.span(decl).start.to_int(), name)
			if at >= 0 {
				return MemberSite(
					path: module.path.clone(),
					text: module.source.clone(),
					start: at,
				)
			}
		}
	}

	return null
}

fn location(docs List[Open], site MemberSite, name String) String {
	starts := line_starts(site.text)
	a := position_at(site.text, starts, site.start)
	b := position_at(site.text, starts, site.start + name.length())
	return (
		"[{\"uri\":"
		+ json_quote(uri_of_file(docs, site.path))
		+ ",\"range\":{\"start\":{\"line\":"
		+ f"{a.line},\"character\":{a.character}"
		+ "},\"end\":{\"line\":"
		+ f"{b.line},\"character\":{b.character}"
		+ "}}}]"
	)
}

// The declaration of the member whose name is written at `offset`, or `null` when it is
// not a member of a project type.
export fn member_site(
	path,
	source String,
	overlay Map[String, String],
	offset Int,
) MemberSite? {
	ast := parse(0, source)
	hit := member_at(ast, source, offset)
	if hit == null { return null }

	done := checked(path, overlay)
	if done == null { return null }

	target := ast.span(ast.lhs(hit.node))
	ty := type_over(done.hir, done.file, target.start, target.end)

	if ty != null and is_struct_ty(ty) {
		owner := done.hir.structs[struct_idx(ty)].name
		field := data_member(done, owner, hit.name, NK_TYPE_DECL, OCC_FIELD)
		if field != null { return field }
	}

	if ty != null {
		method := method_site(done, receiver_name(type_show(done.hir, ty)), hit.name)
		if method != null { return method }
	}

	// `Enum.Case`: the value in front of the dot names the enum.
	lhs := ast.lhs(hit.node)
	if ast.tag(lhs) != NK_IDENT { return null }

	owner := ast.strings.get(ast.lhs(lhs)).clone()
	return data_member(done, owner, hit.name, NK_ENUM_DECL, OCC_CASE)
}

// The `textDocument/definition` result for the member written at `position`, or `null`
// when the cursor is not on a member of a project type.
export fn member_definition(
	docs List[Open],
	path,
	source String,
	overlay Map[String, String],
	position Position,
) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	found := member_site(path, source, overlay, offset)
	if found == null { return null }

	ast := parse(0, source)
	hit := member_at(ast, source, offset)
	if hit == null { return null }

	return location(docs, found, hit.name)
}
