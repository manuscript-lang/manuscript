// ms: allow_effect std.fs.read

// The operations of a built-in type, read from the interfaces `core/intrinsics.ms`
// declares for it, so a diagnostic lists the members the standard library defines.
import (
	Bytes from "@std/bytes.ms",
	read_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",

	NK_INTERFACE_DECL from "@syntax/ast.ms",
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

// The names of the operations the standard library declares for `receiver`
// (`String`, `Int32`); empty when it has no intrinsics file or no interface.
export fn intrinsic_members(stdlib_root, receiver String) List[String] {
	var names = List[String]()
	if stdlib_root.is_empty() { return names }

	raw := read_file(join([stdlib_root.clone(), "core", "intrinsics.ms"]))
	text := raw.wait().get_or(Bytes()).decode_utf8() or ""
	if text.is_empty() { return names }

	ast := parse(0, text)

	for decl in ast.decls {
		if ast.tag(decl) != NK_INTERFACE_DECL { continue }
		if not describes(ast.strings.get(ast.lhs(decl)), receiver) { continue }

		ex := ast.rhs(decl).to_int()

		for k in 0..ast.extra[ex + 1].to_int() {
			member := ast.extra[ex + 2 + k]
			names.append(ast.strings.get(ast.lhs(member)).clone())
		}
	}

	return names
}
