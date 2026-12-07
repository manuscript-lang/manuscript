// The lint rules `ms check --only lint` can report and `ms help` describes
// (src/tooling/lint_rules.c).

export type LintRule {
	code, family String
	error Bool
	repair String
}

export fn lint_rules() List[LintRule] {
	return [
		LintRule(
			"MSL001",
			"Trailing whitespace",
			false,
			"delete the spaces or tabs at the end of the line; `ms check --only lint --fix` does it",
		),
		LintRule(
			"MSL002",
			"Missing final newline",
			false,
			"end the file with a newline; `ms check --only lint --fix` does it",
		),
		LintRule(
			"MSL102",
			"Unused import",
			false,
			"remove the import or use the name; `ms check --only lint --fix` removes it",
		),
		LintRule(
			"MSL103",
			"Unreachable statement",
			false,
			"delete the statement or the `return`, `break` or `continue` before it",
		),
		LintRule(
			"MSL106",
			"Match arm binding shadows a type or case",
			true,
			"rename the binding to a lowercase name, or write the case with its payload in a helper",
		),
		LintRule(
			"MSL107",
			"Nested match",
			true,
			"bind the outer payload with an early exit, use a compatible trailing `?`, or call a small helper",
		),
		LintRule(
			"MSL108",
			"nullable matched with only a payload arm and null",
			false,
			"use `if value := ... { ... }` with `else { ... }`, or a nullable method such as `get_or(default)` or `map`",
		),
		LintRule(
			"MSL109",
			"Result matched with only ok and error",
			false,
			"use a trailing `?`, `if value := ... { ... }` with `else { ... }`, or a Result method such as `get_or(default)`, `is_error` or `err`",
		),
		LintRule(
			"MSL110",
			"get() on a nullable without a default",
			false,
			"use `if value := ... { ... }`, or write `get_or(default)`",
		),
		LintRule(
			"MSL111",
			"Loop that never waits or exits",
			true,
			"wait inside the loop (sleep, or wait on a promise or a pipe), or return",
		),
		LintRule(
			"MSL112",
			"Unconditional recursion",
			true,
			"add a base case that returns before the recursive call",
		),
		LintRule(
			"MSL114",
			"Resource closed at scope end with an uncalled flush",
			true,
			"call `name.flush()?` (or `sync`, `commit`) before the scope ends, or close the resource explicitly",
		),
		LintRule(
			"MSL115",
			"Promise dropped as soon as it is made",
			false,
			"bind the promise and call `wait()` on it, or pass it to `wait_all`; dropping a promise cancels it",
		),
		LintRule(
			"MSL116",
			"Undeclared effect",
			false,
			"permit it with `// ms: allow_effect <effect>` above the function or in the file header, or move the call to the caller, or take a capability parameter",
		),
		LintRule(
			"MSL117",
			"Integer literal interpolated into text",
			false,
			"drop the `f` so braces are plain text, or write `\\{4\\}` for literal braces in `f\"...\"` text; delete the braces to write the number",
		),
		LintRule(
			"MSL118",
			"Length compared with zero",
			true,
			"write `xs.is_empty()` or `not xs.is_empty()`; `ms check --only lint --fix` does it",
		),
		LintRule(
			"MSL120",
			"nullable chained after a map get",
			true,
			"write `map.get_or(key, default)`; `ms check --only lint --fix` does it",
		),
		LintRule(
			"MSL121",
			"Default overridden by a one-line if",
			true,
			"write `x := if c { b } else { a }`; `ms check --only lint --fix` does it for a literal or name default",
		),
		LintRule(
			"MSL122",
			"Counter loop written as a while",
			true,
			"write `for i in start..end { ... }` and drop `i += 1`; `ms check --only lint --fix` does it",
		),
		LintRule(
			"MSL123",
			"Index loop that only reads xs[i]",
			false,
			"write `for item in xs { ... }` and use `item`",
		),
		LintRule(
			"MSL124",
			"Loop that appends or adds into a fresh accumulator",
			false,
			"write `xs.map(x => ...)`, `xs.filter(x => ...)` or `xs.sum()`",
		),
		LintRule(
			"MSL125",
			"Loop that appends every element",
			false,
			"write `out.extend(xs)`",
		),
		LintRule(
			"MSL126",
			"Binding returned on the next line",
			true,
			"write `return <expression>`",
		),
		LintRule(
			"MSL127",
			"Map entry rebuilt from its own lookup",
			true,
			"write `m[k] -= v` (or `+=`, `*=`, `/=`, `%=`)",
		),
		LintRule(
			"MSL128",
			"Final return the end of the function already makes",
			true,
			"delete the final `return ok()` (`Void!`) or `return` (`Void`)",
		),
		LintRule(
			"MSL129",
			"Void! outcome ignored with get_or(null)",
			true,
			"write `void call()`; `ms check --only lint --fix` does it",
		),
		LintRule(
			"MSL130",
			"Statement get() on a Result",
			false,
			"write `call()?` in a function that returns a Result (`main` can return `Void!`), or `void call()` to ignore the outcome",
		),
		LintRule(
			"MSL131",
			"Result printed as a value",
			false,
			"write `call()?` in a function that returns a Result, or `if value := call() { ... }` to read the success",
		),
		LintRule(
			"MSL132",
			"slice result replaced by a fallback",
			false,
			"write `xs.slice(a, b)?`, or clamp the end with `min(end, xs.length())` before slicing",
		),
		LintRule(
			"MSL133",
			"`//` after an operand reads like floor division",
			false,
			"`//` starts a comment, so the number after it is ignored; Int `/` already truncates, so write `a / 2`",
		),
		LintRule(
			"MSL134",
			"Void value bound or printed",
			false,
			"call `xs.sort()` or `xs.reverse()` as a statement, or use `sorted()` or `reversed()` for a new list",
		),
		LintRule(
			"MSL135",
			"`to_string()` on Bytes",
			false,
			"`bytes.to_string()` renders `Bytes(104, 105)`; write `ok_or(bytes.decode_utf8(), Error(\"not UTF-8\", kind: \"EBADMSG\"))?` for the text",
		),
		LintRule(
			"MSL136",
			"Invalid effect directive",
			true,
			"use `// ms: allow_effect <pattern>` or `// ms: effect <name>` (user declarations may not use the reserved `std.*` prefix)",
		),
	]
}

// The rule for `code`, matched case-insensitively.
export fn lint_rule(code String) LintRule? {
	want := code.upper()
	for rule in lint_rules() {
		if rule.code == want { return rule }
	}
	return null
}

// Whether a finding of `code` fails `ms check --only lint` without `--deny-warnings`.
export fn lint_is_error(code String) Bool {
	rule := lint_rule(code)
	if rule == null { return true }

	return rule.error
}
