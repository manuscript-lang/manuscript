// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// The methods and types the bundled modules declare
// (`fn List[T].length() Int { ... }`), by receiver and name, so hover and
// go-to-definition can show the declaration of a method the checker implements as an
// intrinsic.
import (
	working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file from "@std/os/fs.ms",

	declaration_text from "./declaration_text.ms",
	find_stdlib_root from "@project/stdlib.ms",
	Ast,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	find_name from "@tooling/occurrences.ms",
)

// Where a method's name is written.
export type MethodSite {
	path String
	name_start Int
}

export type StdIndex {
	built Bool = false
	methods Map[String, MethodSite] = Map[String, MethodSite]()
}

// The receiver written before the method name of fn declaration `decl`, or empty.
export fn receiver_of(ast Ast, decl UInt32) String {
	ex := ast.rhs(decl).to_int()
	idx := ex + 4 + ast.extra[ex + 2].to_int() * 2
	if idx >= ast.extra.length() or ast.extra[idx] == 0 { return "" }

	return ast.strings.get(ast.extra[idx]).clone()
}

export fn std_index_build() StdIndex {
	var index = StdIndex(built: true)
	root := find_stdlib_root(working_directory().get_or("."))
	if root == null { return index }

	found := glob(root, GlobOptions(patterns: ["**/*.ms"]))
	if found.is_error() { return index }

	for entry in found.get() {
		path := f"{root}/{entry.path}"
		raw := read_file(path).wait()
		if raw.is_error() { continue }

		text := raw.get().into_string()
		if text == null { continue }

		ast := parse(0, text)

		for decl in ast.decls {
			tag := ast.tag(decl)
			is_type := (
				tag == NK_TYPE_DECL
				or tag == NK_ENUM_DECL
				or tag == NK_INTERFACE_DECL
				or tag == NK_TYPE_ALIAS
				or tag == NK_EXTERN_TYPE
			)
			if tag != NK_FN_DECL and not is_type { continue }

			recv := if is_type { "type" } else { receiver_of(ast, decl) }
			if recv.is_empty() { continue }

			name := ast.strings.get(ast.lhs(decl)).clone()
			at := find_name(text, ast.span(decl).start.to_int(), name)
			if at < 0 { continue }

			index.methods[if is_type { f"type {name}" } else { f"{recv}.{name}" }] = MethodSite(
				path: path.clone(),
				name_start: at,
			)
		}
	}

	return index
}

// The hover text of the declaration at `site`.
export fn site_declaration(site MethodSite) String? {
	raw := read_file(site.path).wait()
	if raw.is_error() { return null }

	text := raw.get().into_string()
	if text == null { return null }

	return declaration_text(text, parse(0, text), site.name_start)
}
