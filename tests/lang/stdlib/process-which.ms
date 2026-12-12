// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	env_vars, set_env, unset_env from "@std/os/env.ms",
	chmod, create_directory, temporary, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	change_directory, which, working_directory from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
	expect_equal from "@std/test/test.ms",
)

type SearchEnvironment {
	directory String
	path, extensions String?
}

fn restore_variable(name &String, value &String?) Void! {
	if value == null { return unset_env(name) }
	return set_env(name, value.clone())
}

fn move SearchEnvironment.close() Void! {
	restore_variable("PATH", self.path)?
	restore_variable("PATHEXT", self.extensions)?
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
	values := env_vars()?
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
	blocked := lexical_path(root.clone()).join(["blocked"]).text
	first := lexical_path(root.clone()).join(["first"]).text
	second := lexical_path(root.clone()).join(["second"]).text
	create_directory(blocked, false)?
	create_directory(first, false)?
	create_directory(second, false)?
	create_directory(lexical_path(blocked.clone()).join([f"probe{suffix}"]).text, false)?

	expected := lexical_path(first.clone()).join([f"probe{suffix}"]).text
	make_program(expected)?
	make_program(lexical_path(second.clone()).join([f"probe{suffix}"]).text)?
	set_env(
		"PATH", f"{separator}{blocked}{separator}{first}{separator}{second}{separator}"
	)?
	set_env("PATHEXT", ".EXE;.CMD")?
	expect_equal(which("probe"), expected)?
	expect_equal(which("missing-manuscript-program"), null)?
	expect_equal(which(""), null)?

	mode_path := lexical_path(first).join([f"mode{suffix}"]).text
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
	path := lexical_path(directory.path()).join([name.clone()]).text
	make_program(path)?
	set_env("PATH", directory.path())?
	set_env("PATHEXT", ".EXE;.CMD")?
	expect_equal(which(name), path)?
	set_env("PATH", "")?

	forward := path.replace("\\", "/")
	native := if windows { path.replace("/", "\\") } else { path.clone() }
	expect_equal(which(forward), forward)?
	expect_equal(which(native), native)?

	missing := lexical_path(directory.path()).join(["missing.EXE"]).text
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
	selected := lexical_path(root.clone()).join([f"selected{selected_suffix}"]).text
	make_program(selected)?
	make_program(lexical_path(root.clone()).join(["selected.CMD"]).text)?
	make_program(lexical_path(root.clone()).join(["ignored.EXE"]).text)?
	set_env(path_key, root)?
	set_env(extension_key, ".RUN;.CMD")?
	expect_equal(which("selected"), selected)?
	expect_equal(which(lexical_path(root.clone()).join(["selected"]).text), selected)?
	expect_equal(which("ignored"), null)?

	default_suffix := if windows { ".CMD" } else { "" }
	default_path := lexical_path(root.clone()).join([f"default{default_suffix}"]).text
	make_program(default_path)?
	unset_env(extension_key)?
	expect_equal(which("default"), default_path)?
	change_directory(root)?
	set_env(path_key, "")?
	expect_equal(which("default"), null)?

	relative := if windows { ".\\default.CMD" } else { "./default" }
	expect_equal(which(relative), relative)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
