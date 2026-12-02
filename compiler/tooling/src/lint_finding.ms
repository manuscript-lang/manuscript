// One lint finding: a rule code, its message, and an optional edit
// (src/tooling/lint.h).

export type LintFinding {
	code, message String
	start, end UInt32
	has_fix Bool = false
	fix_start, fix_end UInt32 = 0
	replacement String = ""
}

// A finding at `start` with the message of its rule.
export fn lint_finding(code String, start UInt32, message String) LintFinding {
	return LintFinding(
		code: code.clone(),
		message: message.clone(),
		start: start,
		end: start,
	)
}
