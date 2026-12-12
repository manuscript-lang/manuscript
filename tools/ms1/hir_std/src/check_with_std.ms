// Test support: type-checks program text that imports the real standard library
// (`Bytes`, `Decimal`, ...), which a one-module `check_ast` cannot resolve.
import (
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",

	check_project_hir from "@hir/check_project.ms",
	HirModule, hir_module_new from "@hir/hir.ms",
	load_project_overlay from "@project/loader.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// Checks `source` as a file of the test's working directory, which finds the standard
// library the way `ms` does (the nearest `src/stdlib` above it). The text is an
// overlay: nothing is written. A failed load comes back as a module with one `load`
// diagnostic.
// ms: allow_effect std.system.read
export fn check_source_with_std(source &String) HirModule {
	cwd := working_directory().get_or(".")
	path := lexical_path(lexical_path(cwd.clone()).join(["__hir_test_source.ms"]).text).normalize().text
	graph := load_project_overlay(path, {path.clone(): source.clone()})

	if graph.is_error() {
		var failed = hir_module_new()
		failed.diags.append(
			Diagnostic("load", Span(0, 0, 0), graph.err().message.clone())
		)
		return failed
	}

	return check_project_hir(graph.get())
}
