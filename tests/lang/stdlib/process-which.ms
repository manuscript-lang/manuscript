// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	change_directory,
	environment,
	set_environment,
	which,
	working_directory from "@std/os/env.ms",
	chmod, create_directory, temporary, write_file from "@std/os/fs.ms",
	path as to_path from "@std/os/path.ms",
	Os, os from "@std/os/system.ms",
	expect_equal from "@std/test/test.ms",
)

type SearchEnvironment {
	directory String
	path, extensions String?
}

fn move SearchEnvironment.close() Void! {
	set_environment("PATH", self.path.clone())?
	set_environment("PATHEXT", self.extensions.clone())?
	change_directory(self.directory)?
}

fn saved_variable(values &Map[String, String], name &String) String? {
	windows := os() == Os.Windows

	for entry in values.entries() {
		key := if windows { entry.key.upper() } else { entry.key.clone() }
		if key == name { return entry.value.clone() }
	}

	return null
}

fn save_search_environment() SearchEnvironment! {
	values := environment()?
	return ok(SearchEnvironment(
		path: saved_variable(values, "PATH"),
		extensions: saved_variable(values, "PATHEXT"), directory: working_directory()?
	))
}

fn make_program(path &String) Void! {
	write_file(path, "#!/bin/sh\nexit 0\n", false).wait()?
	chmod(path, 493)?
}

test "which preserves PATH order and rejects directories and nonexecutable files" {
	directory := temporary("manuscript-which-order-")?
	_restore := save_search_environment()?
	windows := os() == Os.Windows
	separator := if windows { ";" } else { ":" }
	suffix := if windows { ".EXE" } else { "" }
	root := directory.path()
	blocked := to_path(root.clone()).join(["blocked"]).text
	first := to_path(root.clone()).join(["first"]).text
	second := to_path(root.clone()).join(["second"]).text
	create_directory(blocked, false)?
	create_directory(first, false)?
	create_directory(second, false)?
	create_directory(to_path(blocked.clone()).join([f"probe{suffix}"]).text, false)?

	expected := to_path(first.clone()).join([f"probe{suffix}"]).text
	make_program(expected)?
	make_program(to_path(second.clone()).join([f"probe{suffix}"]).text)?
	set_environment(
		"PATH", f"{separator}{blocked}{separator}{first}{separator}{second}{separator}"
	)?
	set_environment("PATHEXT", ".EXE;.CMD")?
	expect_equal(which("probe"), expected)?
	expect_equal(which("missing-manuscript-program"), null)?
	expect_equal(which(""), null)?

	mode_path := to_path(first).join([f"mode{suffix}"]).text
	write_file(mode_path, "fixture", false).wait()?
	chmod(mode_path, 384)?
	expect_equal(which("mode") != null, windows)?
	chmod(mode_path, 493)?
	expect_equal(which("mode"), mode_path)?
}

test "which accepts suffixed names and explicit paths without searching PATH" {
	directory := temporary("manuscript-which-path-")?
	_restore := save_search_environment()?
	windows := os() == Os.Windows
	name := if windows { "program.EXE" } else { "program.bin" }
	path := to_path(directory.path()).join([name.clone()]).text
	make_program(path)?
	set_environment("PATH", directory.path())?
	set_environment("PATHEXT", ".EXE;.CMD")?
	expect_equal(which(name), path)?
	set_environment("PATH", "")?

	forward := path.replace("\\", "/")
	native := if windows { path.replace("/", "\\") } else { path.clone() }
	expect_equal(which(forward), forward)?
	expect_equal(which(native), native)?

	missing := to_path(directory.path()).join(["missing.EXE"]).text
	expect_equal(which(missing), null)?
}

test "which honors PATHEXT defaults and skips empty PATH entries" {
	directory := temporary("manuscript-which-extensions-")?
	_restore := save_search_environment()?
	windows := os() == Os.Windows
	root := directory.path()
	path_key := if windows { "pAtH" } else { "PATH" }
	extension_key := if windows { "pAtHeXt" } else { "PATHEXT" }
	selected_suffix := if windows { ".RUN" } else { "" }
	selected := to_path(root.clone()).join([f"selected{selected_suffix}"]).text
	make_program(selected)?
	make_program(to_path(root.clone()).join(["selected.CMD"]).text)?
	make_program(to_path(root.clone()).join(["ignored.EXE"]).text)?
	set_environment(path_key, root)?
	set_environment(extension_key, ".RUN;.CMD")?
	expect_equal(which("selected"), selected)?
	expect_equal(which(to_path(root.clone()).join(["selected"]).text), selected)?
	expect_equal(which("ignored"), null)?

	default_suffix := if windows { ".CMD" } else { "" }
	default_path := to_path(root.clone()).join([f"default{default_suffix}"]).text
	make_program(default_path)?
	set_environment(extension_key, null)?
	expect_equal(which("default"), default_path)?
	change_directory(root)?
	set_environment(path_key, "")?
	expect_equal(which("default"), null)?

	relative := if windows { ".\\default.CMD" } else { "./default" }
	expect_equal(which(relative), relative)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
