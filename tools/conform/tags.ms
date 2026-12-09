// The tag vocabulary of the corpus and the rules that derive tags from source text,
// shared by `lint`, `retag` and `harvest`.

// Feature-area tags. Stdlib modules are `stdlib-<module>`; anything else is rejected by
// `lint`.
TAGS List[String] := [
	"lexer", "layout", "parser", "formatter", "types", "generics", "interfaces",
	"closures", "match", "destructuring", "try-result", "optional", "scope-cleanup",
	"faults", "strings", "lists", "maps", "sets", "numbers", "decimal", "interpolation",
	"records", "alternatives", "control-flow", "functions", "modules", "projects",
	"diagnostics", "mutation", "json-protocol", "docs", "examples", "perf", "fuzz",
	"bench", "stdlib", "cli", "testing", "aliasing", "tier-core", "tier-stdlib",
	"tier-io", "cancellation", "defaults", "lowering", "ownership", "resources",
	"syntax", "text", "var-parameters", "cleanup", "promises"
]
// Projects that bind sockets, wait for signals or spawn processes; they are checked,
// not run.
HOSTILE_IMPORTS List[String] := [
	"http", "net", "tls", "websocket", "sse", "fetch", "process", "terminal", "system",
	"random", "time"
]
// Modules that read or write the host; they put a fixture in the `io` tier.
IO_IMPORTS List[String] := ["fs", "path", "log", "system"]

export fn tag_allowed(tag String) Bool {
	if TAGS.contains(
		tag
	) { return true }
	return tag.starts_with("stdlib-") and tag.length() > "stdlib-".length()
}

export fn hostile(text String) Bool {
	for name in imports_of(text) {
		if HOSTILE_IMPORTS.contains(name) { return true }
	}
	return false
}

// Whether `name` is a module name: lowercase letters and digits only.
fn is_module_name(name String) Bool {
	return (
		name != ""
		and name.chars().all(
			c => ((c >= "a" and c <= "z") or (c >= "0" and c <= "9"))
		)
	)
}

// The module name at the start of `rest`, the text after `"@std/`: what follows the
// last
// `/` of the path up to the first `.` or closing quote.
fn module_after(rest String) String {
	dot := rest.index_of(".") or rest.length()
	quote := rest.index_of("\"") or rest.length()
	path := rest.slice(0, if dot < quote { dot } else { quote })
	return path.slice((path.last_index_of("/") or (-1)) + 1, path.length()).clone()
}

// The names of the `@std/...` modules `text` imports, sorted and without repeats.
export fn imports_of(text String) List[String] {
	var found = List[String]()
	var rest = text.clone()

	while true {
		at := rest.index_of("\"@std/") or (-1)
		if at < 0 { break }

		rest = rest.slice(at + 6, rest.length()).clone()

		name := module_after(rest.clone())
		if is_module_name(name) and not found.contains(name) {
			found.append(name.clone())
		}
	}

	found.sort()
	return found
}

// The milestone tier of a program: stdout and the test harness are part of the core
// language experience, so `io` and `testing` do not raise it.
export fn tier_of(imports List[String]) String {
	others := imports.filter(
		name => name != "io" and name != "testing"
	).map(name => name.clone())
	if others.is_empty() { return "tier-core" }

	for name in others {
		if IO_IMPORTS.contains(
			name
		) or HOSTILE_IMPORTS.contains(name) { return "tier-io" }
	}
	return "tier-stdlib"
}

MUTATING_CALLS := [
	".add(", ".append(", ".push(", ".insert(", ".remove(", ".set(", ".clear("
]

// Whether `line` assigns to a member or an element: `a.b = ...`.
fn assigns_member(line String) Bool {
	trimmed := line.trim_start()
	at := trimmed.index_of(" = ") or (-1)
	if at < 0 { return false }

	left := trimmed.slice(0, at)
	return left.contains(".") and not left.contains(" ")
}

// Whether the text changes a value in place.
fn mutates_in_place(text String) Bool {
	if MUTATING_CALLS.any(call => text.contains(call)) { return true }
	if text.contains(
		"[0] = "
	) or text.contains("] = ") { return true }

	return text.split("\n").any(line => assigns_member(line))
}

// The text a `var x = v` or `x := v` line binds, or empty.
fn bound_value(trimmed String) String {
	mark := if trimmed.starts_with(
		"var "
	) { " = " } else { " := " }
	at := trimmed.index_of(mark) or (-1)
	if at < 0 { return "" }

	return trimmed.slice(at + mark.length(), trimmed.length()).trim().clone()
}

// Whether `text` is only a name or a path of names.
fn is_plain(right String) Bool {
	return right.chars().all(
		c => (
			(c >= "a" and c <= "z")
			or (c >= "A" and c <= "Z")
			or (c >= "0" and c <= "9")
			or c == "_"
			or c == "."
		)
	)
}

// Programs whose answer can depend on assignment sharing: explicit `.clone()`, or a
// binding of one name to another next to an in-place mutation. Over-tagging is safe.
export fn aliasing_dependent(text String) Bool {
	if text.contains(
		".clone()"
	) { return true }
	if not mutates_in_place(text) { return false }

	return text.split("\n").any(
		line => bound_value(line.trim()) != "" and is_plain(
			bound_value(line.trim())
		)
	)
}

// Keyword rules: a text that contains the first of a pair gets the second as a tag.
TAG_RULES List[List[String]] := [
	["match ", "match"],
	["try ", "try-result"],
	["Result[", "try-result"],
	["?", "optional"],
	["some(", "optional"],
	["interface ", "interfaces"],
	["impl ", "interfaces"],
	["case ", "alternatives"],
	["fn(", "closures"],
	[" -> ", "closures"],
	["List[", "lists"],
	["Map[", "maps"],
	["Set[", "sets"],
	["Decimal", "decimal"],
	["Float", "numbers"],
	["panic", "faults"],
	[".get(", "faults"],
	["for ", "control-flow"],
	["while ", "control-flow"],
	["if ", "control-flow"],
	["type ", "records"],
	["var ", "mutation"],
	["test \"", "testing"],
	["import ", "modules"],
	["String", "strings"],
]

// Whether `line` has a text literal that holds a brace.
fn has_braced_text(line String) Bool {
	quote := line.index_of("\"") or (-1)
	return quote >= 0 and line.slice(quote, line.length()).contains("{")
}

// The tags the text's shape gives: generics, destructuring and interpolation.
fn shape_tags(text String) List[String] {
	var tags = List[String]()
	if text.contains("fn ") and text.contains("[T") {
		tags.append("generics")
	}
	if text.contains(
		"] :="
	) or text.contains("} :=") { tags.append("destructuring") }
	if text.split("\n").any(
		line => has_braced_text(line)
	) { tags.append("interpolation") }
	return tags
}

// The tag a fixture gets from the phase it runs in.
fn phase_tag(phase String) String {
	if phase == "parse" { return "parser" }
	if phase == "check" { return "diagnostics" }
	if phase == "test" { return "testing" }

	return ""
}

// Feature tags from the source text (conservative keyword rules).
export fn tags_for(text, phase String) List[String] {
	var tags = TAG_RULES.filter(
		rule => text.contains(rule[0])
	).map(rule => rule[1].clone())
	tags.extend(shape_tags(text))

	imports := imports_of(text)
	for name in imports { tags.append(f"stdlib-{name}") }
	tags.append(tier_of(imports))
	if aliasing_dependent(text) {
		tags.append("aliasing")
	}
	if phase_tag(phase) != "" { tags.append(phase_tag(phase)) }
	if tags.all(tag => tag.starts_with("tier-")) {
		tags.append("functions")
	}
	return sorted_unique(tags)
}

export fn sorted_unique(items List[String]) List[String] {
	var out = List[String]()
	var ordered = items.clone()
	ordered.sort()
	for item in ordered {
		if out.is_empty() or out[out.length() - 1] != item {
			out.append(item.clone())
		}
	}
	return out
}

// A lowercase ASCII slug of `text`, at most 60 characters.
export fn slugify(text String) String {
	var out = ""
	var dash = true

	for index in 0..text.length() {
		c := text.slice(index, index + 1).lower()
		alnum := (c >= "a" and c <= "z") or (c >= "0" and c <= "9")

		if alnum {
			out += c
			dash = false
		} else if not dash {
			out += "-"
			dash = true
		}
	}

	while out.ends_with("-") {
		out = out.slice(0, out.length() - 1).clone()
	}
	if out.length() > 60 { out = out.slice(0, 60).clone() }
	return out
}
