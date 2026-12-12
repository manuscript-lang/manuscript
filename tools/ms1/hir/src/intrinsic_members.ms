// The operations of a built-in type, read from the stdlib sources supplied by
// `ProjectGraph`, so a diagnostic lists the members the standard library defines.
import (
	read_fn_param_type_node from "./check_helpers.ms",
	Ast, NK_FN_DECL, NK_INTERFACE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

// Whether the interface `name` describes the operations of `receiver`.
fn describes(name, receiver &String) Bool {
	if name == "ValueOperations" or name == "CloneOperations" { return true }
	if name == "IntegerOperations" {
		return receiver.starts_with("Int") or receiver.starts_with("UInt")
	}
	if name == "SignedIntegerOperations" {
		return (
			receiver == "Int" or receiver == "Int8" or receiver == "Int16"
			or receiver == "Int32"
		)
	}

	return name == f"{receiver}Operations"
}

// The receiver written before the name of the function declared at `decl`
// (`Ordered` in `fn Ordered.max`), or "" for a plain function.
export fn fn_receiver(ast &Ast, decl UInt32) String {
	ex := ast.rhs(decl).to_int()
	idx := ex + 4 + ast.extra[ex + 2].to_int() * 2
	if idx >= ast.extra.length().to_int_wrapping() or ast.extra[idx] == 0 { return "" }

	return ast.strings.get(ast.extra[idx]).clone()
}

// The source of the bundled module `rel`, if supplied by the project loader.
fn bundled_source(stdlib_sources &Map[String, String], rel &String) String {
	return (stdlib_sources.get(rel) or "").clone()
}

// Whether `receiver` is a member of `Ordered` in `collections/ordering.ms`: the
// integers, the floats and String.
fn is_ordered(receiver &String) Bool {
	return (
		receiver.starts_with("Int") or receiver.starts_with("UInt")
		or receiver.starts_with("Float") or receiver == "String"
	)
}

// The names of the functions the prelude's core module declares on the generic type
// `head` (`Result`, `nullable`): `fn Result[T, E].get_or`.
export fn declared_methods(
	stdlib_sources &Map[String, String], head &String
) List[String] {
	var names = List[String]()
	text := bundled_source(stdlib_sources, "core/core.ms")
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
// functions `collections/ordering.ms` writes once for every ordered type. Empty when
// the standard library sources are not supplied.
export fn intrinsic_members(
	stdlib_sources &Map[String, String], receiver &String
) List[String] {
	var names = List[String]()
	text := bundled_source(stdlib_sources, "core/intrinsics.ms")
	if text.is_empty() { return names }

	if is_ordered(receiver) {
		ordering := parse(0, bundled_source(stdlib_sources, "collections/ordering.ms"))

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

// The bound each method of `collections/collections.ms` puts on the first type
// parameter of its receiver, by `Head.method`: `fn List[T Comparable].max` gives
// `List.max/0` -> `Comparable` (the count is of parameters after the receiver, as
// `sort` has a form with and one without a bound). A method with no bound is absent.
export fn receiver_bounds(stdlib_sources &Map[String, String]) Map[String, String] {
	var out = Map[String, String]()
	text := bundled_source(stdlib_sources, "collections/collections.ms")
	if text.is_empty() { return out }

	ast := parse(0, text)

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		receiver := fn_receiver(ast, decl)
		open := receiver.index_of("[") or receiver.length()
		head := receiver.slice(0, open)
		if head.is_empty() { continue }

		info := ast.type_param_info(decl)
		if info.is_empty() or info[0].bounds.is_empty() { continue }

		bound := ast.strings.get(ast.lhs(info[0].bounds[0])).clone()
		arity := ast.extra[ast.rhs(decl).to_int() + 2]
		out[f"{head}.{ast.strings.get(ast.lhs(decl))}/{arity}"] = bound
	}

	return out
}

// `text` without the closing parenthesis a type's span takes from the parameter list
// around it.
fn without_stray_close(text &String) String {
	var depth = 0

	for i in 0..text.length().to_int_wrapping() {
		c := text.slice(i.to_uint64_wrapping(), (i + 1).to_uint64_wrapping())
		if c == "(" { depth += 1 }
		if c == ")" and depth == 0 {
			return text.slice(0, i.to_uint64_wrapping()).clone()
		}

		if c == ")" { depth -= 1 }
	}

	return text.clone()
}

// The first parameter of each method of `collections/collections.ms` that takes one, by
// `Head.method/arity`, as `name`, the type as written and the receiver's first type
// parameter, tab separated: `fn var List[T].sort(compare fn(T, T) Int)` gives
// `List.sort/1` -> `compare\tfn(T, T) Int\tT`.
export fn receiver_first_params(
	stdlib_sources &Map[String, String]
) Map[String, String] {
	var out = Map[String, String]()
	text := bundled_source(stdlib_sources, "collections/collections.ms")
	if text.is_empty() { return out }

	ast := parse(0, text)

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		receiver := fn_receiver(ast, decl)
		open := receiver.index_of("[") or receiver.length()
		head := receiver.slice(0, open)
		ex := ast.rhs(decl).to_int()
		arity := ast.extra[ex + 2]
		if head.is_empty() or arity == 0 { continue }

		name := ast.strings.get(ast.extra[ex + 3]).clone()
		node := read_fn_param_type_node(ast, ex, arity.to_int(), 0)
		at := ast.spans[node.to_int()]
		written := without_stray_close(text.slice(
			at.start.to_int().to_uint64_wrapping(), at.end.to_int().to_uint64_wrapping()
		))
		params := ast.type_params(decl)
		if params.is_empty() { continue }

		out[f"{head}.{ast.strings.get(ast.lhs(decl))}/{arity}"] = f"{name}\t{written}\t{params[0]}"
	}

	return out
}

// The types a type set declared in `collections/collections.ms` admits (`Numeric`), in
// order.
export fn type_set_members(
	stdlib_sources &Map[String, String], name &String
) List[String] {
	var members = List[String]()

	for line in bundled_source(stdlib_sources, "collections/collections.ms").split(
		"\n"
	) {
		marker := f"type {name} = "
		at := line.index_of(marker)
		if at == null { continue }

		for part in line.slice(at + marker.length(), line.length()).split("|") {
			members.append(part.trim().clone())
		}
	}

	return members
}
