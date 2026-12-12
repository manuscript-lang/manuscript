// ms: allow_effect std.console.write

// `ms1 help`, `ms1 <command> --help` and a bare `ms1`: the pages the C `ms` prints
// (src/cli/help_command.c).
import (
	stderr, stdout from "@std/io/io.ms",

	HelpPage, help_pages from "./help_pages.ms",
)

// Commands of ms1 that the C `ms` has no page for.
INTERNAL := ["load", "parse-dir"]
SUGGEST_LIMIT := 3
DISTANCE_MAX := 64

fn page_of(name &String) HelpPage? {
	for page in help_pages() {
		if page.name == name and name != "top" { return page.clone() }
	}
	return null
}

// The text of the page of `command`, empty for a command without one.
export fn help_page_text(command &String) String {
	page := page_of(command)
	if page == null { return "" }

	return text_of(page)
}

fn text_of(page &HelpPage) String {
	return f"{page.lines.join("\n")}\n"
}

// A page's text, or the command list for none.
fn shown(page &HelpPage?) String {
	if page == null { return top_text() }
	return text_of(page)
}

fn top_text() String {
	return text_of(help_pages()[0].clone())
}

// The edit distance between two names; names past DISTANCE_MAX bytes are far.
fn edit_distance(a, b &String) Int {
	if (
		a.length().to_int_wrapping() > DISTANCE_MAX
		or b.length().to_int_wrapping() > DISTANCE_MAX
	) {
		return DISTANCE_MAX
	}

	left := a.view_bytes()
	right := b.view_bytes()
	var previous = (0..right.length() + 1).map(column => column)

	for row in 1..left.length() + 1 {
		var current = [row]

		for column in 1..right.length() + 1 {
			substitution := (
				previous[column - 1].to_int_wrapping()
				+ (if left.get(row - 1) == right.get(column - 1) { 0 } else { 1 })
			)
			best := [
				previous[column] + 1, current[column - 1] + 1,
				substitution.to_uint64_wrapping()
			].sorted((x, y) => (x - y).to_int_wrapping())[0]
			current.append(best)
		}

		previous = current
	}

	return previous[right.length()].to_int_wrapping()
}

fn looks_like_path(name &String) Bool {
	return (
		name.contains("/") or name.contains("\\") or name.ends_with(".ms")
		or name.ends_with(".toml")
	)
}

fn commands_list() List[String] {
	return help_pages().filter(page => page.name != "top").map(
		page => page.name.clone()
	)
}

fn unknown_command(name &String) Int {
	var text = f"unknown command: {name}\n"
	var best = ""
	var best_distance = SUGGEST_LIMIT

	for command in commands_list() {
		distance := edit_distance(name, command)

		if distance < best_distance {
			best = command.clone()
			best_distance = distance
		}
	}

	if not best.is_empty() {
		text += f"Did you mean 'ms {best}'?\n"
	} else if looks_like_path(name) {
		text += f"'{name}' looks like a path; commands come first, e.g. 'ms run {name}' or 'ms check {name}'.\n"
	}

	text += f"Commands: {commands_list().join(", ")}. Run 'ms --help' for details.\n"
	void stderr().write(text).get()
	return 2
}

fn is_help_flag(arg &String) Bool {
	return arg == "-h" or arg == "--help"
}

// True when `-h` or `--help` appears before a `--`.
fn help_requested(args &List[String]) Bool {
	for arg in args {
		if arg == "--" { return false }
		if is_help_flag(arg) { return true }
	}

	return false
}

// The status of a help request, or null when `args` asks for something else.
export fn help_route(args &List[String]) Int? {
	if args.is_empty() {
		void stdout().write(top_text()).get()
		return 0
	}

	if args[0] == "help" {
		return help_command(args.slice(1, args.length()).get())
	}
	if (
		not args[0].starts_with("-") and not commands_list().contains(args[0])
		and not INTERNAL.contains(args[0])
	) {
		return unknown_command(args[0])
	}
	if not help_requested(args) { return null }

	page := page_of(args[0])
	if page == null and not args[0].starts_with("-") { return null }

	void stdout().write(shown(page)).get()
	return 0
}

fn help_command(args &List[String]) Int {
	if help_requested(args) {
		void stdout().write(shown(page_of("help"))).get()
		return 0
	}

	if args.is_empty() {
		void stdout().write(top_text()).get()
		return 0
	}

	if args.length() > 1 {
		void (
			stderr()
			.write(
				"usage: ms help [command | code]\nRun 'ms --help' to list commands.\n"
			)
			.get()
		)
		return 2
	}

	page := page_of(args[0])
	if page == null { return unknown_command(args[0]) }

	void stdout().write(text_of(page)).get()
	return 0
}
