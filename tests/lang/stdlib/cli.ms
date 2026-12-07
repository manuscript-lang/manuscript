// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Arg,
	Command,
	Flag,
	FlagKind,
	Matches,
	UsageStyle,
	command from "@std/cli/command.ms",
	expect_contains,
	expect_equal,
	expect_error,
	expect_ok,
	expect_value,
	fail from "@std/test/test.ms",
)

type ServeOptions {
	port Int
	mode, root String
	verbose Bool
	tags List[String]
}

fn serve(options ServeOptions) Int! {
	return ok(options.port)
}

fn common_flags() List[Flag] {
	return [
		Flag(
			name: "verbose",
			kind: FlagKind.Bool,
			short: "v",
			persistent: true,
			help: "Print more",
		)
	]
}

fn serve_command() Command {
	return command[ServeOptions](
		name: "serve",
		about: "Run the server",
		flags: [
			Flag("port", FlagKind.Int, "p", "8080", "Listen port"),
			Flag(
				"mode",
				FlagKind.String,
				default: "dev",
				choices: ["dev", "prod"],
			),
			Flag("tags", FlagKind.List),
		],
		args: [Arg("root", "Directory to serve")],
		run: options => serve(options),
	)
}

type AddOptions {
	name String
	extra List[String]
	dry_run Bool
	url String?
}

fn remote_group() Command {
	add := command[AddOptions](
		name: "add",
		flags: [Flag("dry-run", FlagKind.Bool)],
		args: [
			Arg("name"),
			Arg("url", required: false),
			Arg("extra", required: false, rest: true),
		],
		run: options => ok(
			options.extra.length() + (
				if options.dry_run { 100 } else { 0 }
			) + (if options.url != null { 10 } else { 0 })
		),
	)
	return Command(name: "remote", about: "Manage remotes", children: [add])
}

fn app() Command {
	return Command(
		name: "tool",
		about: "Manage projects",
		flags: common_flags(),
		children: [serve_command(), remote_group()],
	)
}

fn run(argv List[String]) Matches! {
	parsed := app().parse(argv)
	if parsed.is_error() { return error(parsed.err().clone()) }

	match parsed.get() {
		Run(matches) => return ok(matches.clone())
		Help(text) => return ok(Matches(path: [text.clone()]))
	}
}

fn failure(argv List[String]) String! {
	result := app().parse(argv)
	if result.is_ok() { return error(Error("accepted", kind: "EIO")) }

	return ok(result.err().message.clone())
}

test "nested command resolves path and typed options" {
	matches := (expect_ok(run(["serve", "site"]))?)
	expect_equal(matches.path, ["tool", "serve"])?
	expect_equal(matches.int("port"), 8080)?
	expect_equal(matches.string("mode"), "dev")?
	expect_equal(matches.string("root"), "site")?
	expect_equal(matches.bool("verbose"), false)?
}

test "run rejects paths outside this command root" {
	leaf := Command(name: "build", exec: matches => ok(29))
	tool := Command(name: "tool", exec: matches => ok(17), children: [leaf])
	expect_equal(tool.run(Matches(path: [])).is_error(), true)?
	expect_equal(tool.run(Matches(path: ["other"])).is_error(), true)?
	expect_equal(tool.run(Matches(path: ["other", "build"])).is_error(), true)?
	expect_equal(tool.run(Matches(path: ["build"])).is_error(), true)?
	expect_equal(tool.run(Matches(path: ["tool", "missing"])).is_error(), true)?
	expect_equal(tool.run(Matches(path: ["tool"])).get(), 17)?
	expect_equal(tool.run(Matches(path: ["tool", "build"])).get(), 29)?
}

test "flags take values in every spelling and persistent flags work on both sides" {
	matches := (
		expect_ok(
			run(
				[
					"-v", "serve", "--port=9090", "-p", "7", "--mode", "prod", "--tags",
					"a", "--tags=b", "--", "-x"
				]
			)
		)?
	)
	expect_equal(matches.int("port"), 7)?
	expect_equal(matches.string("mode"), "prod")?
	expect_equal(matches.list("tags"), ["a", "b"])?
	expect_equal(matches.string("root"), "-x")?
	expect_equal(matches.bool("verbose"), true)?

	after := (expect_ok(run(["serve", "site", "--verbose", "--no-verbose"]))?)
	expect_equal(after.bool("verbose"), false)?
}

test "optional and rest arguments" {
	matches := (expect_ok(run(["remote", "add", "origin"]))?)
	expect_equal(matches.string("name"), "origin")?
	expect_equal(matches.string_or_null("url"), null)?

	full := (expect_ok(run(["remote", "add", "origin", "u", "x", "y"]))?)
	expect_equal(full.list("extra"), ["x", "y"])?
	expect_equal(full.string_or_null("url"), "u")?
}

test "usage errors name the problem" {
	expect_equal(failure(["serve"])?, "cli: missing required root")?
	expect_equal(failure(["serve", "a", "b"])?, "cli: unexpected argument b")?
	(
		expect_equal(
			failure(["serve", "a", "--port", "x"])?,
			"cli: flag port: x is not an integer",
		)?
	)
	(
		expect_equal(
			failure(["serve", "a", "--port", "1.5"])?,
			"cli: flag port: 1.5 is not an integer",
		)?
	)
	(
		expect_equal(
			failure(["serve", "a", "--mode", "x"])?,
			"cli: flag mode: x is not one of dev, prod",
		)?
	)
	(
		expect_equal(
			failure(["serve", "a", "--port"])?,
			"cli: flag --port needs a value",
		)?
	)
	expect_equal(failure(["serve", "a", "--nope"])?, "cli: unknown flag --nope")?
	expect_equal(failure(["bogus"])?, "cli: unknown command bogus for tool")?
	(
		expect_equal(
			failure(["remote", "bogus"])?,
			"cli: unknown command bogus for tool remote",
		)?
	)
}

test "help is generated for groups, leaves and the help word" {
	root := expect_value(app().help())?
	expect_contains(root, "Usage:\n  tool <command> [flags]")?
	expect_contains(root, "  serve   Run the server")?
	expect_contains(root, "-v, --verbose  Print more")?

	leaf := expect_value(app().help(["serve"]))?
	expect_contains(leaf, "Usage:\n  tool serve [flags] <root>")?
	expect_contains(leaf, "-p, --port <int>       Listen port (default 8080)")?
	expect_contains(leaf, "Global Flags:")?
	expect_equal(app().help(["nope"]), null)?

	via_word := (expect_ok(run(["help", "serve"]))?)
	expect_contains(via_word.path[0], "tool serve")?

	group := (expect_ok(run(["remote"]))?)
	expect_contains(group.path[0], "Manage remotes")?

	flag := (expect_ok(run(["serve", "--help"]))?)
	expect_contains(flag.path[0], "Run the server")?
}

test "float flags reject NaN and infinities" {
	ratio := Command(name: "x", flags: [Flag(name: "ratio", kind: FlagKind.Float)])
	for text in ["NaN", "Infinity", "-Infinity"] {
		(
			expect_equal(
				(
					expect_error(
						ratio.parse(["--ratio", text.clone()])
					)?
				).message,
				f"cli: flag ratio: {text} is not a number",
			)?
		)
	}
	void expect_ok(ratio.parse(["--ratio", "1e5"]))?

	bad_default := Command(
		name: "x",
		flags: [Flag(name: "ratio", kind: FlagKind.Float, default: "NaN")],
	)
	(
		expect_contains(
			(expect_error(bad_default.parse([]))?).message,
			"default NaN does not fit",
		)?
	)
}

test "schema mistakes are reported before parsing" {
	duplicate := Command(
		name: "x",
		flags: [
			Flag(name: "a", kind: FlagKind.Bool),
			Flag(name: "a", kind: FlagKind.String),
		],
	)
	expect_contains((expect_error(duplicate.parse([]))?).message, "duplicate flag a")?

	bad_default := Command(
		name: "x",
		flags: [Flag(name: "n", kind: FlagKind.Int, default: "z")],
	)
	(
		expect_contains(
			(expect_error(bad_default.parse([]))?).message,
			"default z does not fit",
		)?
	)

	rest_first := Command(name: "x", args: [Arg(name: "a", rest: true), Arg(name: "b")])
	expect_contains((expect_error(rest_first.parse([]))?).message, "must be last")?

	order := Command(name: "x", args: [Arg(name: "a", required: false), Arg(name: "b")])
	expect_contains((expect_error(order.parse([]))?).message, "follows an optional")?

	reserved := Command(name: "x", children: [Command(name: "help")])
	(
		expect_contains(
			(expect_error(reserved.parse([]))?).message,
			"bad command name help",
		)?
	)
}

fn handled(argv List[String]) Int! {
	tool := app()
	parsed := tool.parse(argv)
	if parsed.is_error() { return error(parsed.err().clone()) }

	match parsed.get() {
		Run(matches) => return tool.run(matches)
		Help(_) => return ok(-1)
	}
}

test "handlers receive the decoded options record" {
	expect_equal(expect_ok(handled(["serve", "site", "-p", "9090"]))?, 9090)?
	expect_equal(expect_ok(handled(["serve", "site"]))?, 8080)?
	expect_equal(expect_ok(handled(["-v", "serve", "site"]))?, 8080)?
}

test "optional, rest and dashed names decode into record fields" {
	expect_equal(expect_ok(handled(["remote", "add", "o"]))?, 0)?
	(
		expect_equal(
			expect_ok(
				handled(
					[
						"remote", "add", "o", "u", "x", "y", "--dry-run"
					]
				)
			)?,
			112,
		)?
	)
}

test "a record that does not match the schema is reported when the handler runs" {
	mismatched := command[ServeOptions](name: "bad", run: options => ok(0))
	tool := Command(name: "tool", children: [mismatched])
	parsed := (expect_ok(tool.parse(["bad"]))?)

	match parsed {
		Run(matches) => {
			expect_contains(
				(expect_error(tool.run(matches))?).message,
				"does not match",
			)?
		}
		Help(_) => return fail("help")
	}
}

test "help rows without text carry no trailing spaces" {
	quiet := Command(
		name: "t",
		args: [Arg("file")],
		children: [
			Command(name: "sub"),
			Command(name: "other-long", about: "Other"),
		],
	)
	text := expect_value(quiet.help())?
	expect_contains(text, "  sub        \n".trim_end() + "\n")?
	expect_contains(text, "  file\n")?
	for line in text.split("\n") {
		expect_equal(line, line.trim_end())?
	}
}

test "a usage style replaces the unknown-option and missing-value wording" {
	tool := Command(
		name: "tool",
		usage: UsageStyle(
			unknown_flag: "unknown option {flag} for tool {command}",
			missing_value: "{flag} needs a value for tool {command}",
		),
		children: [Command(name: "sub", flags: [Flag("name")])],
	)
	unknown := tool.parse(["sub", "--bogus"])
	expect_equal(unknown.err().message, "unknown option --bogus for tool sub")?

	missing := tool.parse(["sub", "--name"])
	expect_equal(missing.err().message, "--name needs a value for tool sub")?
}
// expect-exit: 0
// expect-tests: passed=13 failed=0
