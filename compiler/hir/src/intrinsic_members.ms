// ms: allow_effect std.fs.read

// The operations of a built-in type, read from the interfaces `core/intrinsics.ms`
// declares for it, so a diagnostic lists the members the standard library defines.
import (
	Bytes from "@std/bytes.ms",
	read_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",

	Ast, NK_FN_DECL, NK_INTERFACE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

// Whether the interface `name` describes the operations of `receiver`.
fn describes(name, receiver String) Bool {
	if name == "ValueOperations" or name == "CloneOperations" { return true }
	if name == "IntegerOperations" {
		return receiver.starts_with("Int") or receiver.starts_with("UInt")
	}
	if name == "SignedIntegerOperations" {
		return (
			receiver == "Int"
			or receiver == "Int8"
			or receiver == "Int16"
			or receiver == "Int32"
		)
	}

	return name == f"{receiver}Operations"
}

// The receiver written before the name of the function declared at `decl`
// (`Ordered` in `fn Ordered.max`), or "" for a plain function.
export fn fn_receiver(ast Ast, decl UInt32) String {
	ex := ast.rhs(decl).to_int()
	idx := ex + 4 + ast.extra[ex + 2].to_int() * 2
	if idx >= ast.extra.length() or ast.extra[idx] == 0 { return "" }

	return ast.strings.get(ast.extra[idx]).clone()
}

// The source of the bundled module `rel` under the standard-library root.
fn bundled_source(stdlib_root, rel String) String {
	raw := read_file(join([stdlib_root.clone(), rel.clone()]))
	return raw.wait().get_or(Bytes()).decode_utf8() or ""
}

// Whether `receiver` is a member of `Ordered` in `collections/ordering.ms`: the
// integers, the floats and String.
fn is_ordered(receiver String) Bool {
	return (
		receiver.starts_with("Int")
		or receiver.starts_with("UInt")
		or receiver.starts_with("Float")
		or receiver == "String"
	)
}

// The names of the functions the prelude's core module declares on the generic type
// `head` (`Result`, `Optional`): `fn Result[T, E].get_or`.
export fn declared_methods(stdlib_root, head String) List[String] {
	var names = List[String]()
	if stdlib_root.is_empty() { return names }

	text := bundled_source(stdlib_root, "core/core.ms")
	if text.is_empty() { return names }

	ast := parse(0, text)

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		receiver := fn_receiver(ast, decl)
		open := receiver.index_of("[") or receiver.length()
		written := receiver.slice(0, open)
		if written != head { continue }

		names.append(ast.strings.get(ast.lhs(decl)).clone())
	}

	return names
}

// The names of the operations the standard library declares for `receiver` (`String`,
// `Int32`), which are all primitives: the interfaces of `core/intrinsics.ms` and the
// functions
// `collections/ordering.ms` writes once for every ordered type. Empty when the
// standard library is not found.
export fn intrinsic_members(stdlib_root, receiver String) List[String] {
	var names = List[String]()
	if stdlib_root.is_empty() { return names }

	text := bundled_source(stdlib_root, "core/intrinsics.ms")
	if text.is_empty() { return names }

	if is_ordered(receiver) {
		ordering := parse(0, bundled_source(stdlib_root, "collections/ordering.ms"))

		for decl in ordering.decls {
			if ordering.tag(decl) != NK_FN_DECL { continue }
			if fn_receiver(ordering, decl) != "Ordered" { continue }

			names.append(ordering.strings.get(ordering.lhs(decl)).clone())
		}
	}

	ast := parse(0, text)

	for decl in ast.decls {
		if ast.tag(decl) != NK_INTERFACE_DECL { continue }
		if not describes(ast.strings.get(ast.lhs(decl)), receiver) { continue }

		ex := ast.rhs(decl).to_int()

		for k in 0..ast.extra[ex + 1].to_int() {
			member := ast.extra[ex + 2 + k]
			name := ast.strings.get(ast.lhs(member)).clone()
			names.append(name)
		}
	}

	return names
}
