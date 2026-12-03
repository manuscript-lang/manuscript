// ms: allow_effect std.console.write

// `ms1 help <code>`: the rule family and usual repair of diagnostic and lint codes
// (src/cli/explain_command.c).
import (
	stderr, stdout from "@std/io/io.ms",

	ExplainDocument, ExplainEntry from "./report_json.ms",
	explain_code from "@tooling/diag_codes.ms",
	render from "@tooling/json_document.ms",
	lint_rule from "@tooling/lint_rules.ms",
)

// One code's entry: a diagnostic code has no severity, a lint code has one.
type Entry {
	code, family, repair, severity String
}

fn find_entry(code String) Entry? {
	info := explain_code(code)
	if info != null {
		return Entry(info.code.clone(), info.title.clone(), info.hint.clone(), "")
	}

	rule := lint_rule(code)
	if rule == null { return null }

	return Entry(
		rule.code.clone(),
		rule.family.clone(),
		rule.repair.clone(),
		if rule.error { "error" } else { "warning" },
	)
}

fn print_entry(entry Entry) String {
	if entry.severity.is_empty() {
		return f"{entry.code}: {entry.family}\n  repair: {entry.repair}\n"
	}
	return f"{entry.code}: {entry.family} ({entry.severity})\n  repair: {entry.repair}\n"
}

fn json_entry(entry Entry) ExplainEntry {
	return ExplainEntry(
		entry.code.clone(),
		entry.family.clone(),
		entry.repair.clone(),
		if entry.severity.is_empty() { null } else { entry.severity.clone() },
	)
}

// A diagnostic or lint code such as MS2001 or MSL110.
export fn looks_like_code(text String) Bool {
	if not text.starts_with(
		"MS"
	) or text.length() < 3 { return false }

	c := text.view_bytes().get(2).to_int()
	return (c >= 48 and c <= 57) or (c >= 65 and c <= 90)
}

// Explains each code of `args`; `--json` makes one document of them.
export fn explain_command(args List[String]) Int {
	json := args.contains("--json")
	var status = 0
	var codes = 0
	var entries = List[ExplainEntry]()
	var text = ""

	for arg in args {
		if arg == "--json" { continue }

		codes += 1

		entry := find_entry(arg)

		if entry == null {
			void stderr().write(f"ms help: unknown diagnostic code {arg}\n").get()
			status = 1
		} else if json {
			entries.append(json_entry(entry))
		} else {
			text += print_entry(entry)
		}
	}

	if codes == 0 {
		void (
			stderr()
			.write(
				"ms help: pass a command name or at least one diagnostic code\n"
			)
			.get()
		)
		return 2
	}

	if json {
		text = f"{render(ExplainDocument(1, entries.clone()))}\n"
	}
	void stdout().write(text).get()
	return status
}
