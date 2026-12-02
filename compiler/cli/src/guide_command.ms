// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// `ms1 dev doc` and `ms1 search`: the standard-library documentation snapshot as JSON,
// and the pages and ranked matches of the same snapshot (src/cli/doc_command.c,
// src/cli/search_symbol_command.c).
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	working_directory from "@std/os/env.ms",
	list, read_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",

	find_stdlib_root from "@project/stdlib.ms",
	json_escape_string from "@tooling/diag_fmt.ms",
	ApiModule, StdSource, guide_build from "@tooling/guide.ms",
	guide_json from "@tooling/guide_json.ms",
	guide_index, guide_page from "@tooling/guide_pages.ms",
	LibraryMatch, library_matches from "@tooling/guide_search.ms",
	one_spaced from "@tooling/search_text.ms",
)

// The most matches `ms search` shows, and its default.
DEFAULT_LIMIT := 5
MAX_LIMIT := 10
// The text an answer may hold before it is cut.
OUTPUT_BUDGET := 3500

// `dev doc` takes no options.
type DocOptions {
}

type SearchOptions {
	json Bool
	limit String
	words List[String]
}

fn collect_sources(root, prefix String, var out List[StdSource]) Void! {
	entries := list(join([root.clone(), prefix.clone()]).trim_end_chars("/"))?

	for entry in entries.sorted((a, b) => a.name.compare(b.name)) {
		relative := if prefix.is_empty() { entry.name.clone() } else { f"{prefix}{entry.name}" }

		if entry.directory {
			collect_sources(root, f"{relative}/", out)?
		} else if entry.name.ends_with(".ms") {
			raw := read_file(join([root.clone(), relative.clone()])).wait()?
			out.append(StdSource(relative.clone(), raw.into_string() or ""))
		}
	}
}

// Documents the bundled standard library, read from its sources.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
fn load_guide() List[ApiModule]! {
	root := find_stdlib_root(working_directory()?)
	if root == null {
		return error(
			Error(
				"cannot find the standard library; set MS_STDLIB_DIR or install ms1 under a prefix with lib/ms"
			)
		)
	}

	var sources = List[StdSource]()
	collect_sources(root, "", sources)?
	return ok(guide_build(sources))
}

fn say(text String) Void {
	void stdout().write(text.clone()).get()
}

fn doc_text() String! => ok(guide_json(load_guide()?))

// `text` cut to `limit` characters with an ellipsis.
fn clip(text String, limit Int) String {
	if text.length() <= limit { return text.clone() }
	return f"{text.slice(0, limit - 1)}\u{2026}"
}

fn print_text(matches List[LibraryMatch]) String {
	var out = ""

	for m in matches {
		out += f"{m.name}  {m.kind}  {m.definition}\n"
		if not m.signature.is_empty() and m.signature != f"{m.name} {m.name}" {
			out += f"  {clip(m.signature, 200)}\n"
		}
		if not m.doc.is_empty() { out += f"  // {clip(one_spaced(m.doc), 160)}\n" }
		if not m.effects.is_empty() { out += f"  {m.effects}\n" }
		out += f"  details: ms search {m.name}\n"
	}

	if out.length() > OUTPUT_BUDGET {
		return f"{out.slice(0, OUTPUT_BUDGET)}\n[... output cut; use a longer name ...]\n"
	}

	return out
}

fn print_json(query String, matches List[LibraryMatch]) String {
	var entries = List[String]()

	for m in matches {
		var entry = f"    \{\n      \"name\": {json_escape_string(m.name)},\n      \"kind\": {json_escape_string(m.kind)},\n      \"definition\": {json_escape_string(m.definition)}"
		if not m.signature.is_empty() {
			entry += f",\n      \"type\": {json_escape_string(m.signature)}"
		}
		if not m.doc.is_empty() { entry += f",\n      \"doc\": {json_escape_string(m.doc)}" }
		if not m.effects.is_empty() {
			entry += f",\n      \"effects\": {json_escape_string(m.effects)}"
		}
		entries.append(f"{entry},\n      \"origin\": \"std\"\n    \}")
	}

	body := if entries.is_empty() { "[]" } else { f"[\n{entries.join(",\n")}\n  ]" }
	return f"\{\n  \"format\": 1,\n  \"query\": {json_escape_string(query)},\n  \"project_total\": 0,\n  \"matches\": {body}\n\}\n"
}

fn search_command_run(options SearchOptions) Int! {
	var limit = DEFAULT_LIMIT

	if not options.limit.is_empty() {
		n := options.limit.parse_int()

		if n == null or n < 1 {
			void (
				stderr()
				.write(
					"ms search: --limit needs a positive number, e.g. ms search Config --limit 3\n"
				)
				.get()
			)
			return ok(2)
		}

		limit = if n < MAX_LIMIT { n } else { MAX_LIMIT }
	}

	modules := load_guide()?
	query := options.words.join(" ")

	if query.trim().is_empty() {
		say(guide_index(modules))
		return ok(0)
	}

	if options.words.length() == 1 and not options.json {
		page := guide_page(modules.clone(), query)

		if page.found {
			say(page.text)
			return ok(0)
		}
	}

	matches := library_matches(modules, query, options.words.length(), limit, 0)

	if options.json {
		say(print_json(query, matches))
	} else if matches.is_empty() {
		say(
			f"No project or standard-library symbol like \"{query}\". Try a shorter name.\n"
		)
	} else {
		say(print_text(matches))
	}

	return ok(0)
}

export fn search_command() Command {
	return command[SearchOptions](
		name: "search",
		about: "Find a standard-library symbol or module by name or meaning",
		flags: [
			Flag("json", FlagKind.Bool, help: "Emit versioned JSON"),
			Flag(
				"limit",
				help: "The most matches to show (default 5, at most 10)",
				default: "",
			),
		],
		args: [
			Arg(
				"words",
				help: "A name, module or words describing what you need",
				required: false,
				rest: true,
			)
		],
		run: options => search_command_run(options),
	)
}

// The command group `dev`, whose `doc` prints the snapshot.
export fn dev_command() Command {
	return Command(
		name: "dev",
		about: "Developer commands",
		children: [
			command[DocOptions](
				name: "doc",
				about: "Print the standard-library documentation snapshot as JSON",
				run: options => doc_run(),
			)
		],
	)
}

fn doc_run() Int! {
	say(doc_text()?)
	return ok(0)
}
