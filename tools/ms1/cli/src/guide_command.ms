// ms: allow_effect std.system.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// `ms1 dev doc` and `ms1 search`: the standard-library documentation snapshot as JSON,
// and the pages and ranked matches of the same snapshot (src/cli/doc_command.c,
// src/cli/search_symbol_command.c).
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	list, read_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",

	SearchDocument, SearchMatch from "./report_json.ms",
	scan_project from "./search_scan.ms",
	find_stdlib_root from "@project/stdlib.ms",
	ApiModule, StdSource, guide_build from "@tooling/guide.ms",
	guide_snapshot from "@tooling/guide_json.ms",
	guide_index, guide_page from "@tooling/guide_pages.ms",
	LibraryMatch, library_matches from "@tooling/guide_search.ms",
	render from "@tooling/json_document.ms",
	ProjectMatch from "@tooling/search_project.ms",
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

fn collect_sources(root, prefix &String, var out &List[StdSource]) Void! {
	entries := list(
		lexical_path(root.clone()).join([prefix.clone()]).text.trim_end_chars(
			"/"
		)
	)?

	for entry in entries.sorted((a, b) => a.name.compare(b.name)) {
		relative := if prefix.is_empty() { entry.name.clone() } else { f"{prefix}{entry.name}" }

		if entry.directory {
			collect_sources(root, f"{relative}/", out)?
		} else if entry.name.ends_with(".ms") {
			raw := read_file(lexical_path(root.clone()).join([relative.clone()]).text).wait()?
			out.append(StdSource(relative.clone(), raw.decode_utf8() or ""))
		}
	}
}

// Documents the bundled standard library, read from its sources.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
fn load_guide() List[ApiModule]! {
	root := find_stdlib_root(working_directory()?)
	if root == null {
		return error(Error(
			"cannot find the standard library; set MS_STDLIB_DIR or install ms1 under a prefix with lib/ms"
		))
	}

	var sources = List[StdSource]()
	collect_sources(root, "", sources)?
	return ok(guide_build(sources))
}

fn say(text &String) Void {
	void stdout().write(text.clone()).get()
}

fn doc_text() String! => ok(f"{guide_snapshot(load_guide()?)?}\n")

// `text` cut to `limit` characters with an ellipsis.
fn clip(text &String, limit Int) String {
	if text.length().to_int_wrapping() <= limit { return text.clone() }
	return f"{text.slice(0, (limit - 1).to_uint64_wrapping())}\u{2026}"
}

// One match as `ms search` prints it: a project symbol (which lists its uses) or a
// standard-library one.
type Described {
	name, kind, definition, signature, doc, effects String
	project Bool
	uses List[String] = []
}

fn described_of(m &LibraryMatch) Described {
	return Described(
		m.name.clone(), m.kind.clone(), m.definition.clone(), m.signature.clone(),
		m.doc.clone(), m.effects.clone(), false
	)
}

fn described_project(m &ProjectMatch) Described {
	return Described(
		m.name.clone(), m.kind.clone(), f"{m.path}:{m.line}:{m.column}",
		m.signature.clone(), m.doc.clone(), m.effects.clone(), true, m.uses.clone()
	)
}

// The most uses a project match lists.
USES_SHOWN := 8

fn uses_line(uses &List[String]) String {
	shown := uses.take(USES_SHOWN.to_uint64_wrapping()).join(", ")
	more := if uses.length().to_int_wrapping() > USES_SHOWN { ", ..." } else { "" }
	if uses.is_empty() { return "  used (0)\n" }

	return f"  used ({uses.length()}): {shown}{more}\n"
}

fn print_text(matches &List[Described], project_total Int) String {
	var out = ""
	var projects = 0

	for m in matches {
		out += f"{m.name}  {m.kind}  {m.definition}\n"
		if not m.signature.is_empty() and m.signature != f"{m.name} {m.name}" {
			out += f"  {clip(m.signature, 200)}\n"
		}
		if not m.doc.is_empty() { out += f"  // {clip(one_spaced(m.doc), 160)}\n" }
		if not m.effects.is_empty() { out += f"  {m.effects}\n" }

		if m.project {
			projects += 1
			out += uses_line(m.uses)
		} else {
			out += f"  details: ms search {m.name}\n"
		}
	}

	if project_total > projects {
		out += f"+{project_total - projects} more project matches; use a longer name or --limit\n"
	}
	if out.length().to_int_wrapping() > OUTPUT_BUDGET {
		return f"{out.slice(0, OUTPUT_BUDGET.to_uint64_wrapping())}\n[... output cut; use a longer name ...]\n"
	}

	return out
}

fn print_json(query &String, matches &List[Described], project_total Int) String {
	found := matches.map(
		m => SearchMatch(
			m.name.clone(),
			m.kind.clone(),
			m.definition.clone(),
			if m.project { "project" } else { "std" },
			present(m.signature),
			present(m.doc),
			present(m.effects),
			if m.project {
				m.uses.clone()
			} else {
				null
			}
		)
	)
	return f"{render(SearchDocument(1, query.clone(), project_total, found))}\n"
}

// `text`, or null when it is empty, for a JSON field that is left out then.
fn present(text &String) String? {
	if text.is_empty() { return null }
	return text.clone()
}

fn search_command_run(options &SearchOptions) Int! {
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

	found := scan_project(working_directory()?, options.words.join(""))
	var matches = found.take(limit.to_uint64_wrapping()).map(m => described_project(m))
	exact := found.take(limit.to_uint64_wrapping()).any(m => m.rank == 0)

	if options.words.length() == 1 and not options.json and not exact {
		page := guide_page(modules.clone(), query)

		if page.found {
			say(page.text)
			return ok(0)
		}
	}

	library := library_matches(
		modules, query, options.words.length().to_int_wrapping(),
		limit - matches.length().to_int_wrapping(), matches.length().to_int_wrapping()
	)
	matches.extend(library.map(m => described_of(m)))

	if options.json {
		say(print_json(query, matches, found.length().to_int_wrapping()))
	} else if matches.is_empty() {
		say(
			f"No project or standard-library symbol like \"{query}\". Try a shorter name.\n"
		)
	} else {
		say(print_text(matches, found.length().to_int_wrapping()))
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
				"limit", help: "The most matches to show (default 5, at most 10)",
				default: ""
			),
		],
		args: [Arg(
			"words", help: "A name, module or words describing what you need",
			required: false, rest: true
		)],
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
				run: options => doc_run()
			)
		],
	)
}

fn doc_run() Int! {
	say(doc_text()?)
	return ok(0)
}
