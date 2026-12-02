// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// The methods and types the bundled modules declare
// (`fn List[T].length() Int { ... }`), by receiver and name, so hover and
// go-to-definition can show the declaration of a method the checker implements as an
// intrinsic.
import (
	working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file from "@std/os/fs.ms",

	function_snippet from "./completion_item.ms",
	declaration_text, operation_text from "./declaration_text.ms",
	line_starts, position_at from "./text.ms",
	is_prelude_type_name from "@hir/resolve_diag.ms",
	find_stdlib_root from "@project/stdlib.ms",
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	declaration_comment from "@tooling/doc_comment.ms",
	find_name from "@tooling/occurrences.ms",
)

// Where a method's name is written.
export type MethodSite {
	path String
	name_start Int
	// Written in an `...Operations` interface, which stands for the receiver types it
	// lists: the receiver is put into the declaration when it is shown.
	operation Bool = false
}

// A name a bundled module exports, offered with the import that makes it visible.
export type Importable {
	name, path, documentation, plain, call String
	kind Int
	is_type Bool
}

export type StdIndex {
	built Bool = false
	methods Map[String, MethodSite] = Map[String, MethodSite]()
	importable List[Importable] = []
}

// The path a bundled module is imported by, or `null` for an internal one.
fn module_spec(relative String) String? {
	if relative.starts_with(
		"internal/"
	) { return null }

	name := if relative.starts_with("core/") {
		relative.slice(5, relative.length()).clone()
	} else {
		relative.clone()
	}
	return f"@std/{name}"
}

fn is_prelude_module(spec String) Bool {
	return spec == "@std/core.ms" or spec == "@std/collections/collections.ms"
}

// The exported names of module `text`, imported as `spec`.
export fn importables(ast Ast, text, spec String) List[Importable] {
	var out = List[Importable]()
	starts := line_starts(text)

	for decl in ast.decls {
		tag := ast.tag(decl)
		start := ast.span(decl).start.to_int()
		if ast.lhs(decl) == 0 or not is_exported_at(text, start) { continue }

		is_type := (
			tag == NK_TYPE_DECL
			or tag == NK_ENUM_DECL
			or tag == NK_INTERFACE_DECL
			or tag == NK_TYPE_ALIAS
			or tag == NK_EXTERN_TYPE
		)
		is_fn := tag == NK_FN_DECL
		if not is_type and not is_fn and tag != NK_CONST_DECL { continue }
		if is_fn and not receiver_of(ast, decl).is_empty() { continue }

		name := ast.strings.get(ast.lhs(decl)).clone()
		if is_prelude_module(spec) and is_prelude_type_name(name) { continue }
		if name.starts_with("__") { continue }

		line := position_at(text, starts, start).line + 1
		out.append(
			Importable(
				name: name.clone(),
				path: spec.clone(),
				documentation: declaration_comment(text, start, line),
				plain: name.clone(),
				call: if is_fn {
					function_snippet(ast, decl, name)
				} else {
					name.clone()
				},
				kind: if is_type { 7 } else if is_fn { 3 } else { 21 },
				is_type: is_type,
			)
		)
	}

	return out
}

// The receiver written before the method name of fn declaration `decl`, or empty.
export fn receiver_of(ast Ast, decl UInt32) String {
	ex := ast.rhs(decl).to_int()
	idx := ex + 4 + ast.extra[ex + 2].to_int() * 2
	if idx >= ast.extra.length() or ast.extra[idx] == 0 { return "" }

	return ast.strings.get(ast.extra[idx]).clone()
}

// The receivers an operations interface describes: `*` for every type.
fn operation_receivers(name String) List[String] {
	if name == "ValueOperations" or name == "CloneOperations" { return ["*"] }

	integers := ["Int", "Int8", "Int16", "Int32", "UInt8", "UInt16", "UInt32", "UInt64"]
	if name == "IntegerOperations" { return integers }
	if name == "SignedIntegerOperations" { return ["Int", "Int8", "Int16", "Int32"] }
	if name.ends_with("Operations") {
		return [name.slice(0, name.length() - 10).clone()]
	}

	return []
}

// Whether the bundled module at `path` is loaded into every program.
export fn prelude_path(path String) Bool {
	return (
		path.contains("/stdlib/core/")
		or path.ends_with("/collections/collections.ms")
	)
}

fn is_exported_at(
	text String,
	start Int,
) Bool => (start >= 7 and text.slice(start - 7, start) == "export ")

// The types each alias of a union (`type Ordered = Int | String`) of the module stands
// for.
fn union_members(ast Ast, text String) Map[String, List[String]] {
	var found = Map[String, List[String]]()

	for decl in ast.decls {
		if ast.tag(decl) != NK_TYPE_ALIAS { continue }

		span := ast.span(ast.rhs(decl))
		shown := text.slice(span.start.to_int(), span.end.to_int())
		if not shown.contains("|") { continue }

		found[ast.strings.get(ast.lhs(decl)).clone()] = shown
			.split("|")
			.map(part => part.trim().clone())
	}

	return found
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
		spec := module_spec(entry.path)
		if spec != null {
			index.importable.extend(importables(ast, text, spec))
		}

		unions := union_members(ast, text)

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

			if tag == NK_INTERFACE_DECL {
				iface := ast.strings.get(ast.lhs(decl)).clone()
				ex := ast.rhs(decl).to_int()

				for k in 0..ast.extra[ex + 1].to_int() {
					member := ast.extra[ex + 2 + k]
					member_name := ast.strings.get(ast.lhs(member)).clone()
					member_at := find_name(
						text,
						ast.span(member).start.to_int(),
						member_name,
					)
					if member_at < 0 { continue }

					// A type variable bounded by the interface is received by its name.
					var receivers = operation_receivers(iface)
					receivers.append(iface.clone())
					for receiver in receivers {
						index.methods[f"{receiver}.{member_name}"] = MethodSite(
							path: path.clone(),
							name_start: member_at,
							operation: true,
						)
					}
				}
			}

			recv := if is_type { "type" } else { receiver_of(ast, decl) }

			// A function of a module every program loads is a name anywhere.
			if (
				recv.is_empty()
				and prelude_path(path)
				and is_exported_at(text, ast.span(decl).start.to_int())
			) {
				fname := ast.strings.get(ast.lhs(decl)).clone()
				fat := find_name(text, ast.span(decl).start.to_int(), fname)
				if fat >= 0 {
					index.methods[f"fn {fname}"] = MethodSite(
						path: path.clone(),
						name_start: fat,
					)
				}
			}

			if recv.is_empty() { continue }

			name := ast.strings.get(ast.lhs(decl)).clone()
			at := find_name(text, ast.span(decl).start.to_int(), name)
			if at < 0 { continue }

			site := MethodSite(path: path.clone(), name_start: at)
			index.methods[if is_type { f"type {name}" } else { f"{recv}.{name}" }] = site.clone()

			// A method of a set of types (`fn Ordered.max`) is each member's.
			if is_type { continue }

			for member in unions.get(recv) or [] {
				index.methods[f"{member}.{name}"] = site.clone()
			}
		}
	}

	return index
}

// The hover text of the declaration at `site`; `receiver` is the type it is shown for.
export fn site_declaration(site MethodSite, receiver String) String? {
	raw := read_file(site.path).wait()
	if raw.is_error() { return null }

	text := raw.get().into_string()
	if text == null { return null }
	if site.operation { return operation_text(text, site.name_start, receiver) }

	return declaration_text(text, parse(0, text), site.name_start)
}
