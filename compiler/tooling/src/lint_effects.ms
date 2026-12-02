// Malformed, reserved or widening `// ms:` directives (MSL136)
// (src/tooling/lint_effects.c, src/compiler/check/effects_scan.c).
import (
	Directives,
	SourceLines,
	directives_above,
	directives_header,
	source_lines from "./effect_directives.ms",
	is_method from "./guide.ms",
	LintFinding, lint_finding from "./lint_finding.ms",
	scan_of from "./lint_scan.ms",
	Ast, NK_CONST_DECL, NK_ENUM_DECL, NK_FN_DECL, NK_TYPE_DECL from "@syntax/ast.ms",
)

// The 1-based line of `offset`.
export fn line_of_offset(lines SourceLines, offset Int) Int {
	var low = 0
	var high = lines.starts.length()

	while low < high {
		middle := low + (high - low) / 2

		if lines.starts[middle] <= offset {
			low = middle + 1
		} else {
			high = middle
		}
	}

	return low
}

fn bad_message(text String) String {
	return f"unknown or incomplete `// ms:` directive `{text}`; use `// ms: allow_effect <pattern>` or `// ms: effect <name>`"
}

fn record_bad(found Directives, var findings List[LintFinding]) Void {
	for bad in found.bad {
		findings.append(lint_finding("MSL136", bad.offset, bad_message(bad.text)))
	}
}

// The issues of the directives above the declaration at `offset` and, for the first
// declaration only, of the file header.
fn declaration_issues(
	lines SourceLines,
	offset UInt32,
	first Bool,
	var findings List[LintFinding],
) Void {
	if first { record_bad(directives_header(lines), findings) }

	above := directives_above(lines, line_of_offset(lines, offset.to_int()))
	record_bad(above, findings)
	for effect in above.declared {
		if effect.starts_with("std.") {
			findings.append(
				lint_finding(
					"MSL136",
					offset,
					f"effect `{effect}` uses the reserved `std.` prefix; choose a project-specific name such as `db.write`",
				)
			)
		}
	}
}

// Where the effects scan places a declaration: a method at its name, the rest at their
// first keyword.
fn declaration_pos(source String, ast Ast, decl UInt32) UInt32 {
	start := ast.span(decl).start
	if not is_method(ast, decl) { return start }

	dot := source.slice(start.to_int(), source.length()).index_of(".") or -1
	return if dot < 0 { start } else { start + ((dot + 1).to_uint32() or 0) }
}

// Every MSL136 finding of `source`: functions first, then types and constants, as the
// effects scan visits them.
export fn lint_effect_directives(source String) List[LintFinding] {
	var findings = List[LintFinding]()
	loaded := scan_of(source)
	if loaded == null { return findings }

	lines := source_lines(source)
	ast := loaded.ast
	var first = true

	for pass in 0..2 {
		for decl in ast.decls {
			tag := ast.tag(decl)
			is_extern := ast.extern_decls.contains(decl)
			functions := tag == NK_FN_DECL and not is_extern
			others := (
				tag == NK_TYPE_DECL
				or tag == NK_ENUM_DECL
				or tag == NK_CONST_DECL
				or (tag == NK_FN_DECL and is_extern)
			)

			if (pass == 0 and functions) or (pass == 1 and others) {
				declaration_issues(
					lines,
					declaration_pos(source, ast, decl),
					first,
					findings,
				)
				first = false
			}
		}
	}

	return findings
}
