// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read

import (
	create_directory, remove, temporary_directory, write_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",
	expect_contains, expect_equal, expect_true from "@std/test/test.ms",

	check_file_report,
	check_input_entry,
	check_loaded_graph,
	load_graph_for_build,
	render_input from "./check_file.ms",
	CacheMode, cache_mod_path, cache_mod_store, open_cache from "@cache/cache.ms",
	ModCacheConfig, ModCacheLog, load_project_cached from "@project/loader.ms",
	encode_ast from "@syntax/ast_codec.ms",
)

test "a manifest error is reported at its line and column with that line shown" {
	root := temporary_directory("ms-check-")?
	create_directory(join([root.clone(), "src"]))?

	manifest := join([root.clone(), "ms.toml"])
	write_file(
		manifest.clone(),
		"[project]\nname = \"app\"\nsource = \"src\"\n  colour = \"red\"\n",
	).wait()?

	report := check_file_report(manifest, false, false)
	expect_equal(report.code, 1)?
	expect_contains(report.err, "ms.toml:4:3: resolution: unknown project key colour;")?
	expect_contains(report.err, "  colour = \"red\"")?
	void remove(root, true)
}

test "entry main signature validation rejects parameters and disallowed return types" {
	root := temporary_directory("ms-main-sig-")?
	p_args := join([root.clone(), "args.ms"])
	write_file(p_args.clone(), "export fn main(value Int) Int {\n\treturn value\n}\n").wait()?

	r_args := render_input(check_input_entry(p_args), false, false)
	expect_equal(r_args.code, 1)?
	expect_contains(
		r_args.err,
		"entry must declare fn main; main takes no parameters, so remove them (read program arguments through the standard cli module)",
	)?

	p_ret := join([root.clone(), "ret.ms"])
	write_file(p_ret.clone(), "export fn main() Float {\n\treturn 0.0\n}\n").wait()?

	r_ret := render_input(check_input_entry(p_ret), false, false)
	expect_equal(r_ret.code, 1)?
	expect_contains(
		r_ret.err,
		"entry must declare fn main; main returns Float, so return Void, Void! (an error prints and exits 1), Int?!, or an Int exit status",
	)?

	p_missing := join([root.clone(), "missing.ms"])
	write_file(p_missing.clone(), "fn helper() Int => 1\n").wait()?

	r_missing := render_input(check_input_entry(p_missing), false, false)
	expect_equal(r_missing.code, 1)?
	expect_contains(
		r_missing.err,
		"entry must declare fn main; no main function is declared, so add 'fn main() Void { ... }'",
	)?
	expect_equal(check_file_report(p_missing, false, false).code, 0)?
	void remove(root, true)
}

test "load_project_cached hits on warm load, invalidates edited files, and recovers from corrupt .msmod" {
	root := temporary_directory("ms-modcache-")?
	src_dir := join([root.clone(), "src"])
	create_directory(src_dir.clone())?

	manifest := join([root.clone(), "ms.toml"])
	write_file(
		manifest.clone(),
		"[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n",
	).wait()?

	lib_path := join([src_dir.clone(), "lib.ms"])
	write_file(lib_path.clone(), "export fn helper(x Int) Int => x + 1\n").wait()?

	main_path := join([src_dir.clone(), "main.ms"])
	write_file(
		main_path.clone(),
		"import (helper from \"./lib.ms\")\nexport fn main() Void {\n\tvoid helper(41)\n}\n",
	).wait()?

	cache_root := join([root.clone(), ".ms-cache"])
	var cache = open_cache(cache_root, "0123456789abcdef", CacheMode.On, 67108864)
	cfg := ModCacheConfig(
		mod_dir: cache.mod_dir.clone(),
		compiler_id: cache.compiler_id.clone(),
		read_enabled: true,
	)

	// Cold load: all misses, store each `.msmod`.
	var cold_log = ModCacheLog()
	cold_graph := load_project_cached(manifest.clone(), false, cfg.clone(), cold_log)?
	expect_equal(cold_log.hits, 0)?
	expect_true(cold_log.miss_keys.length() >= 2)?

	for i in 0..cold_log.miss_keys.length() {
		mi := cold_log.miss_mod_indices[i]
		expect_true(
			cache_mod_store(
				cache,
				cold_log.miss_keys[i],
				encode_ast(cold_graph.modules[mi].ast),
			)
		)?
	}

	// Warm load: 100% hits, 0 misses.
	var warm_log = ModCacheLog()
	warm_graph := load_project_cached(manifest.clone(), false, cfg.clone(), warm_log)?
	expect_equal(warm_log.hits, cold_log.miss_keys.length())?
	expect_equal(warm_log.miss_keys.length(), 0)?
	expect_equal(warm_graph.modules.length(), cold_graph.modules.length())?

	// Edit one file: only that file misses.
	write_file(
		lib_path.clone(),
		"export fn helper(x Int) Int => x + 2\n",
		replace: true,
	).wait()?

	var edit_log = ModCacheLog()
	edit_graph := load_project_cached(manifest.clone(), false, cfg.clone(), edit_log)?
	expect_equal(edit_log.hits, warm_log.hits - 1)?
	expect_equal(edit_log.miss_keys.length(), 1)?

	edited_key := edit_log.miss_keys[0].clone()
	edited_mi := edit_log.miss_mod_indices[0]
	expect_true(
		cache_mod_store(
			cache,
			edited_key.clone(),
			encode_ast(edit_graph.modules[edited_mi].ast),
		)
	)?

	// Corrupt that `.msmod`: falls back cleanly to fresh parse.
	corrupt_path := cache_mod_path(cache, edited_key)
	write_file(corrupt_path, "not-a-valid-msmod", replace: true).wait()?

	var rec_log = ModCacheLog()
	rec_graph := load_project_cached(manifest.clone(), false, cfg, rec_log)?
	expect_equal(rec_log.hits, warm_log.hits - 1)?
	expect_equal(rec_log.miss_keys.length(), 1)?
	expect_equal(rec_graph.diags.length(), 0)?
	void remove(root, true)
}

test "load_graph_for_build separates clean graph load from type checking and surfaces graph errors early" {
	root := temporary_directory("ms-load-split-")?
	good := join([root.clone(), "good.ms"])
	write_file(good.clone(), "export fn main() Void {\n\treturn\n}\n").wait()?

	loaded_good := load_graph_for_build(good, false, false)
	expect_true(loaded_good.early == null)?
	expect_true(loaded_good.graph != null)?

	checked_good := check_loaded_graph(loaded_good, false, false, true)
	expect_true(not checked_good.failed())?

	bad_import := join([root.clone(), "bad_import.ms"])
	write_file(
		bad_import.clone(),
		"import (missing from \"./nope.ms\")\nexport fn main() Void {\n\treturn\n}\n",
	).wait()?

	loaded_bad := load_graph_for_build(bad_import, false, false)
	expect_true(loaded_bad.early != null)?
	expect_true(loaded_bad.graph == null)?
	void remove(root, true)
}
