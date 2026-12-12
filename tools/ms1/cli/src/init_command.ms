// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// `ms1 init [--lib | --workspace] [directory]`: writes the files of a new project, library or workspace into a
// directory that holds none of them. Parity with src/cli/init_command.c.
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	create_directory, exists, read_file, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",
)

MAIN String := "import arguments from \"@std/os/env.ms\"\n\nfn main() Void {\n\tprint(f\"Arguments: {args().length()}\")\n}\n"
TEST String := "import expect_equal from \"@std/test/test.ms\"\n\ntest \"arithmetic\" {\n\texpect_equal(2 + 3, 5)?\n}\n"
LIB String := "export fn greeting(name String) String => f\"Hello, {name}\"\n"
LIB_TEST String := "import (\n\texpect_equal from \"@std/test/test.ms\",\n\n\tgreeting from \"./src/lib.ms\",\n)\n\ntest \"greeting\" {\n\texpect_equal(greeting(\"ms\"), \"Hello, ms\")?\n}\n"
WORKSPACE_MAIN String := "import greeting from \"@greeter/lib.ms\"\n\nfn main() Void {\n\tprint(greeting(\"ms\"))\n}\n"
IGNORE String := ".ms-cache/\n"
ATTRIBUTES String := "*.ms text eol=lf\n*.toml text eol=lf\nms.lock text eol=lf\n"

type InitOptions {
	lib, workspace Bool
	directory String?
}

type InitFile {
	name, content String
}

// A manifest name from the directory: lowercase letters, digits, `-` and `_`, else
// `app`.
fn project_name(absolute &String) String {
	var name = ""

	for c in lexical_path(absolute).basename().lower().chars() {
		if c == " " or c == "." {
			name += "-"
		} else if (
			(c >= "a" and c <= "z") or (c >= "0" and c <= "9") or c == "-" or c == "_"
		) {
			name += c
		}
	}

	var start = 0
	var end = name.length()
	while (
		start < end.to_int_wrapping()
		and (
			name.slice(
				start.to_uint64_wrapping(), (start + 1).to_uint64_wrapping()
			) == "-"
			or name.slice(
				start.to_uint64_wrapping(), (start + 1).to_uint64_wrapping()
			) == "_"
		)
	) {
		start += 1
	}
	while (
		end.to_int_wrapping() > start
		and (name.slice(end - 1, end) == "-" or name.slice(end - 1, end) == "_")
	) {
		end -= 1
	}
	return if start == end.to_int_wrapping() {
		"app"
	} else {
		name.slice(start.to_uint64_wrapping(), end)
	}
}

fn manifest(name, entry, extra &String) String {
	return f"[project]\nname = \"{name}\"\nsource = \"./src\"\n{entry}{extra}"
}

// The files to create, as paths below the project directory.
fn plan(options &InitOptions, absolute &String) List[InitFile] {
	if options.workspace {
		app := manifest(
			"app", "entry = \"./src/main.ms\"\n",
			"\n[dependencies]\n\"@greeter\" = { path = \"../libs/greeter\" }\n"
		)
		return [
			InitFile("ms.toml", "[workspace]\nmembers = [\"app\", \"libs/*\"]\n"),
			InitFile("app/ms.toml", app),
			InitFile("app/src/main.ms", WORKSPACE_MAIN.clone()),
			InitFile("app/test.ms", TEST.clone()),
			InitFile("libs/greeter/ms.toml", manifest("greeter", "", "")),
			InitFile("libs/greeter/src/lib.ms", LIB.clone()),
			InitFile("libs/greeter/test.ms", LIB_TEST.clone())
		]
	}

	entry := if options.lib { "" } else { "entry = \"./src/main.ms\"\n" }
	return [
		InitFile("ms.toml", manifest(project_name(absolute), entry, "")),
		InitFile(
			if options.lib { "src/lib.ms" } else { "src/main.ms" },
			if options.lib { LIB.clone() } else { MAIN.clone() }
		),
		InitFile(
			"test.ms", if options.lib { LIB_TEST.clone() } else { TEST.clone() }
		),
	]
}

// Appends `addition` to the file at `path` unless a line passes `present`; creates the
// file when it is missing.
fn append_rule(path, addition &String, present fn(&String) Bool) Void! {
	var existing = ""

	if exists(path).get_or(false) {
		raw := read_file(path).wait()?
		existing = ok_or(raw.decode_utf8(), Error(f"invalid UTF-8 in {path}"))?
	}

	for line in existing.lines() {
		if present(line.trim()) { return ok() }
	}

	separator := if existing.is_empty() or existing.ends_with("\n") { "" } else { "\n" }
	write_file(path, f"{existing}{separator}{addition}", replace: true).wait()?
}

fn ignores_cache(line &String) Bool {
	return (
		line == ".ms-cache" or line == ".ms-cache/" or line == "/.ms-cache"
		or line == "/.ms-cache/"
	)
}

fn pins_sources(line &String) Bool {
	return line.starts_with("*.ms ")
}

fn write_project(absolute &String, files &List[InitFile]) Void! {
	for file in files {
		path := lexical_path(
			lexical_path(absolute.clone()).join([file.name.clone()]).text
		).normalize().text
		create_directory(lexical_path(path).dirname().text, recursive: true)?
		write_file(path, file.content).wait()?
	}

	append_rule(
		lexical_path(absolute.clone()).join([".gitignore"]).text, IGNORE.clone(),
		ignores_cache
	)?
	append_rule(
		lexical_path(absolute.clone()).join([".gitattributes"]).text,
		ATTRIBUTES.clone(), pins_sources
	)?
}

// A path spelled so a command reads it as a file, not an option, and quoted for pasting
// into a shell.
fn shell_path(path &String) String {
	operand := if path.starts_with("-") { f"./{path}" } else { path.clone() }
	var plain = true
	for c in operand.chars() {
		if c <= " " or "'\"\\$`!&;|<>()*?[]{}#~".contains(c) { plain = false }
	}
	if plain { return operand }

	return f"'{operand.replace("'", "'\\''")}'"
}

fn next_step(options &InitOptions, directory &String) String {
	manifest_path := shell_path(
		lexical_path(
			lexical_path(directory.clone()).join(["ms.toml"]).text
		).normalize().text
	)

	if options.workspace {
		app := shell_path(
			lexical_path(
				lexical_path(directory.clone()).join(
					["app/ms.toml"]
				).text
			).normalize().text
		)
		return f"ms run {app}; ms test runs every member from {directory}"
	}

	if options.lib { return f"ms test {manifest_path}" }

	return f"ms run {manifest_path} -- first second"
}

fn say_next(options &InitOptions, directory &String) Void {
	void (
		stdout()
		.write(
			f"Created project in {directory}\nNext: {next_step(options, directory)}\n"
		)
		.get()
	)
}

fn fail(message &String, status Int) Int! {
	void stderr().write(f"{message}\n").get()
	return ok(status)
}

fn run_init(options &InitOptions) Int! {
	if options.lib and options.workspace {
		return fail(
			"unexpected init argument: --workspace; ms init takes --lib or --workspace (not both) and at most one directory, e.g. ms init --lib greeter",
			2,
		)
	}

	directory := options.directory.clone() or "."
	if directory.is_empty() {
		return fail(
			"ms init: the directory is empty; pass a directory name such as ms init hello, or omit it for the current directory",
			2,
		)
	}

	absolute := if lexical_path(directory).is_absolute() {
		lexical_path(directory).normalize().text
	} else {
		lexical_path(lexical_path(working_directory()?).join([directory.clone()]).text).normalize().text
	}
	files := plan(options, absolute)

	for file in files {
		if exists(
			lexical_path(
				lexical_path(absolute.clone()).join(
					[file.name.clone()]
				).text
			).normalize().text
		).get_or(false) {
			shown := lexical_path(
				lexical_path(directory.clone()).join(
					[file.name.clone()]
				).text
			).normalize().text
			return fail(
				f"ms init: {shown} already exists; run it in an empty directory or remove the file first",
				1,
			)
		}
	}

	written := write_project(absolute, files)
	if written.is_error() {
		return fail(
			f"ms init: cannot create project in {directory}; check that the directory is writable",
			1,
		)
	}

	say_next(options, directory)
	return ok(0)
}

export fn init_command() Command {
	return command[InitOptions](
		name: "init",
		about: "Create a runnable project",
		flags: [
			Flag(
				"lib", FlagKind.Bool,
				help: "Create a library with no entry, for sharing as a package"
			),
			Flag(
				"workspace", FlagKind.Bool,
				help: "Create a workspace with an app member and a library member"
			),
		],
		args: [Arg(
			"directory", help: "Where to create it (default: the current directory)",
			required: false
		)],
		run: options => run_init(options),
	)
}
