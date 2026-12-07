// Diagnostic code classification and code explanations.
import from_scalars from "@std/string.ms"

export type CodeInfo {
	code, title, hint String
}

// --- Diagnostic code classification (src/compiler/syntax/diag_codes.c) ---

fn before_sep(text, sep String) String {
	at := text.index_of(sep)
	if at == null {
		return text.clone()
	}

	return text.view_bytes().view(0, at).decode_utf8() or text.clone()
}

fn parse_code(cause String) String {
	if cause.starts_with("string-literal match patterns") {
		return "MS1000"
	}
	if cause.contains("indent") or cause.contains("suite") or cause.contains("tabs") {
		return "MS1002"
	}

	is_lit := (
		cause.contains("UTF-8")
		or cause.contains("scalar")
		or cause.contains("escape")
		or cause.contains("literal")
	)
	if is_lit {
		return "MS1001"
	}

	return "MS1000"
}

fn resolution_code(cause String) String {
	if cause.starts_with("redundant prelude import ") {
		return "MS2003"
	}

	is_mod := (
		cause.contains("module")
		or cause.contains("import")
		or cause.contains("path")
		or cause.contains("alias")
	)
	if is_mod {
		return "MS2002"
	}

	return "MS2001"
}

fn type_code(cause String) String {
	if cause.contains(
		"duplicate argument"
	) { return "MS3002" }
	if cause.contains(
		"missing argument"
	) { return "MS3003" }
	if cause.contains(
		"unknown argument"
	) { return "MS3004" }
	if cause.contains(
		"overlapping implementation"
	) { return "MS3010" }
	if cause.contains(
		"nominal source data"
	) { return "MS3012" }
	if cause.contains(
		"Hashable"
	) { return "MS3021" }
	if cause.contains(
		"captured"
	) { return "MS3030" }
	if cause.contains(
		"recursive"
	) { return "MS3040" }
	if cause.contains(
		"exhaustive"
	) { return "MS3050" }
	if cause.contains(
		"immutable"
	) { return "MS3060" }
	if cause.contains(
		"literal"
	) { return "MS3070" }
	if cause.contains(
		"infer"
	) { return "MS3080" }
	if cause.contains(
		"generic arity"
	) { return "MS3080" }
	if cause.contains(
		"expected "
	) { return "MS3001" }
	if cause.contains(
		"same independently known type"
	) { return "MS3001" }

	return "MS3000"
}

export fn classify_diag(phase, message String) String {
	cause := before_sep(before_sep(message, "; "), " (in ")
	if phase == "parse" {
		return parse_code(cause)
	}
	if phase == "resolution" {
		return resolution_code(cause)
	}
	if phase == "type" {
		return type_code(cause)
	}
	if phase == "lowering" {
		return "MS4000"
	}

	return "MS0000"
}

export fn classify_subcode(family, message String) String? {
	cause := before_sep(message, "; ")

	if family == "MS2001" {
		if cause.contains(
			"unknown binding"
		) { return "MS2001.1" }
		if cause.contains(
			"unknown type"
		) { return "MS2001.2" }
		if cause.contains(
			"unknown or ambiguous member"
		) { return "MS2001.3" }
		if cause.contains(
			"unknown case"
		) { return "MS2001.4" }
		if cause.contains(
			"reuses a prelude name"
		) { return "MS2001.5" }
		if cause.contains("fixture is available only") { return "MS2001.6" }

		return null
	}

	if family == "MS2002" {
		if cause.contains("unknown standard module") { return "MS2002.1" }
		return null
	}

	if family == "MS3000" {
		if cause.contains(
			"is never read"
		) { return "MS3000.1" }
		if cause.contains(
			"is moved here but used again"
		) { return "MS3000.2" }
		if cause.contains(
			"shadows an outer binding"
		) { return "MS3000.4" }
		if cause.contains(
			"this statement discards"
		) { return "MS3000.5" }
		if cause.contains(
			"reachable fallthrough"
		) { return "MS3000.6" }
		if cause.contains(
			"division by zero"
		) { return "MS3000.7" }
		if cause.contains(
			"does not satisfy"
		) { return "MS3000.8" }
		if cause.contains(
			"cannot be constructed"
		) { return "MS3000.9" }
		if cause.contains(
			"cannot move "
		) { return "MS3000.11" }
		if cause.contains(
			"requires a type field"
		) { return "MS3000.12" }
		if cause.contains(
			"parameter"
		) { return "MS3000.18" }
		if cause.contains(
			"does not change its receiver"
		) { return "MS3000.19" }
		if cause.contains("type arguments, found ") { return "MS3000.20" }

		return null
	}

	if family == "MS3001" and cause.contains(
		"expected "
	) { return "MS3001.1" }
	if family == "MS3010" and cause.contains(
		"overlapping implementation"
	) { return "MS3010.1" }
	if family == "MS3012" and cause.contains(
		"implementation receiver must be nominal"
	) { return "MS3012.1" }
	if family == "MS3050" and cause.contains(
		"exhaustive"
	) { return "MS3050.1" }
	if family == "MS3060" and cause.contains(
		"is an immutable binding"
	) { return "MS3060.2" }
	if family == "MS3080" and cause.contains(
		"cannot infer"
	) { return "MS3080.1" }

	return null
}

fn ascii_upper(s String) String {
	bs := s.view_bytes()
	var out = List[Int]()
	var i = 0

	while i < bs.length() {
		b := bs[i].to_int()

		if b >= 97 and b <= 122 {
			out.append(b - 32)
		} else {
			out.append(b)
		}

		i += 1
	}

	return from_scalars(out).get_or(s.clone())
}

export fn explain_code(code String) CodeInfo? {
	k := ascii_upper(code)
	if k == "MS0000" {
		return CodeInfo(
			"MS0000",
			"Unclassified diagnostic",
			"read the message; it names the cause and the fix",
		)
	}
	if k == "MS1000" {
		return CodeInfo(
			"MS1000",
			"Grammar",
			"follow the expected token the message names; block headers end with '{'",
		)
	}
	if k == "MS1001" {
		return CodeInfo(
			"MS1001",
			"Literals and text",
			"fix the literal, escape or encoding the message names",
		)
	}
	if k == "MS1002" {
		return CodeInfo(
			"MS1002",
			"Layout",
			"indent with four spaces (or one tab) and keep each suite aligned",
		)
	}
	if k == "MS2001" {
		return CodeInfo(
			"MS2001",
			"Names and members",
			"apply the `fix` edit (nearest name or import), or declare the name",
		)
	}
	if k == "MS2002" {
		return CodeInfo(
			"MS2002",
			"Modules and imports",
			"check the path, extension and [aliases] entry the message names",
		)
	}
	if k == "MS2003" {
		return CodeInfo(
			"MS2003",
			"Redundant prelude import",
			"delete the import; the prelude already provides it",
		)
	}
	if k == "MS3000" {
		return CodeInfo(
			"MS3000",
			"General typing",
			"read the message; it names the rule and the fix",
		)
	}
	if k == "MS3001" {
		return CodeInfo(
			"MS3001",
			"Exact types and operators",
			"convert explicitly: to_float(), \"{value}\", or an explicit comparison",
		)
	}
	if k == "MS3002" {
		return CodeInfo("MS3002", "Duplicate argument", "pass each argument once")
	}
	if k == "MS3003" {
		return CodeInfo(
			"MS3003",
			"Missing argument",
			"supply the parameter the message names",
		)
	}
	if k == "MS3004" {
		return CodeInfo(
			"MS3004",
			"Unknown argument",
			"use one of the parameter names the message lists",
		)
	}
	if k == "MS3010" {
		return CodeInfo(
			"MS3010",
			"Overlapping implementation",
			"keep one method per name and receiver form",
		)
	}
	if k == "MS3012" {
		return CodeInfo(
			"MS3012",
			"Implementation receiver",
			"implement interfaces for types you declare",
		)
	}
	if k == "MS3021" { return CodeInfo("MS3021", "Hashing", "use a Hashable key type") }
	if k == "MS3030" {
		return CodeInfo(
			"MS3030",
			"Captures",
			"capture a copy with .clone(), or finish using the value first",
		)
	}
	if k == "MS3040" {
		return CodeInfo(
			"MS3040",
			"Recursion",
			"keep recursive types finite and generic arguments stable",
		)
	}
	if k == "MS3050" {
		return CodeInfo(
			"MS3050",
			"Exhaustiveness",
			"add the missing cases or a final `_ => ...`",
		)
	}
	if k == "MS3060" {
		return CodeInfo(
			"MS3060",
			"Mutation",
			"declare the binding with `var`; the `fix` edit rewrites the binding",
		)
	}
	if k == "MS3070" {
		return CodeInfo(
			"MS3070",
			"Numeric literals",
			"use a value inside the type's range",
		)
	}
	if k == "MS3080" {
		return CodeInfo(
			"MS3080",
			"Generic inference",
			"write the type arguments or annotate the binding",
		)
	}
	if k == "MS4000" {
		return CodeInfo(
			"MS4000",
			"Lowering",
			"report this as a compiler bug with the source",
		)
	}
	if k == "MS2001.1" {
		return CodeInfo(
			"MS2001.1",
			"Unknown name",
			"apply the `fix` edit, import the name, or declare it",
		)
	}
	if k == "MS2001.2" {
		return CodeInfo("MS2001.2", "Unknown type", "import the type or declare it")
	}
	if k == "MS2001.3" {
		return CodeInfo(
			"MS2001.3",
			"Unknown member",
			"use one of the members the message lists",
		)
	}
	if k == "MS2001.4" {
		return CodeInfo(
			"MS2001.4",
			"Unknown alternative case",
			"name a case the alternative declares",
		)
	}
	if k == "MS2001.5" {
		return CodeInfo("MS2001.5", "Prelude name reused", "rename the declaration")
	}
	if k == "MS2001.6" {
		return CodeInfo(
			"MS2001.6",
			"Fixture outside tests",
			"declare a make_fixture factory in the test module",
		)
	}
	if k == "MS2002.1" {
		return CodeInfo(
			"MS2002.1",
			"Unknown standard module",
			"check the module name against the standard library",
		)
	}
	if k == "MS3000.1" {
		return CodeInfo(
			"MS3000.1",
			"Unused local binding",
			"use the binding, or name it with a leading '_'",
		)
	}
	if k == "MS3000.2" {
		return CodeInfo(
			"MS3000.2",
			"Use after move",
			"pass `.clone()` to keep the value, or stop using it after the move",
		)
	}
	if k == "MS3000.4" {
		return CodeInfo(
			"MS3000.4",
			"Shadowed binding",
			"rename one binding, or assign to the outer `var`",
		)
	}
	if k == "MS3000.5" {
		return CodeInfo(
			"MS3000.5",
			"Discarded Result",
			"write a trailing `?` to propagate the failure, or handle it",
		)
	}
	if k == "MS3000.6" {
		return CodeInfo("MS3000.6", "Missing return", "return a value on every path")
	}
	if k == "MS3000.7" {
		return CodeInfo("MS3000.7", "Division by zero", "divide by a nonzero value")
	}
	if k == "MS3000.8" {
		return CodeInfo(
			"MS3000.8",
			"Bound not satisfied",
			"use a type that implements the interface",
		)
	}
	if k == "MS3000.9" {
		return CodeInfo(
			"MS3000.9",
			"Interface constructed",
			"construct a type that implements the interface",
		)
	}
	if k == "MS3000.11" {
		return CodeInfo(
			"MS3000.11",
			"Move out of a borrow",
			"take a copy with `.clone()`, or use the value in place",
		)
	}
	if k == "MS3000.12" {
		return CodeInfo(
			"MS3000.12",
			"Assignment target",
			"assign to a type field or a variable",
		)
	}
	if k == "MS3000.18" {
		return CodeInfo(
			"MS3000.18",
			"Parameter not declared var",
			"write `var` before the parameter",
		)
	}
	if k == "MS3000.19" {
		return CodeInfo(
			"MS3000.19",
			"Method does not change its receiver",
			"declare the method `fn var`",
		)
	}
	if k == "MS3000.20" {
		return CodeInfo(
			"MS3000.20",
			"Generic arity",
			"write every required type argument",
		)
	}
	if k == "MS3001.1" {
		return CodeInfo(
			"MS3001.1",
			"Type mismatch",
			"convert explicitly, or change the declared type",
		)
	}
	if k == "MS3010.1" {
		return CodeInfo(
			"MS3010.1",
			"Overlapping implementation",
			"keep one method per name and receiver form",
		)
	}
	if k == "MS3012.1" {
		return CodeInfo(
			"MS3012.1",
			"Implementation receiver",
			"implement interfaces for a type or alternative you declare",
		)
	}
	if k == "MS3050.1" {
		return CodeInfo(
			"MS3050.1",
			"Non-exhaustive match",
			"add the missing cases or a final `_ => ...`",
		)
	}
	if k == "MS3060.2" {
		return CodeInfo(
			"MS3060.2",
			"Immutable binding changed",
			"declare the binding with `var`",
		)
	}
	if k == "MS3080.1" {
		return CodeInfo(
			"MS3080.1",
			"Cannot infer",
			"write the type arguments or annotate the binding",
		)
	}

	return null
}
