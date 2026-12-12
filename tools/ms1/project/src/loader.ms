// ms: allow_effect std.env.read
// ms: allow_effect std.system.read
// ms: allow_effect std.fs.read

// Parallel project & module graph loader.
// Discovers imports in waves, parses each wave concurrently via lock-free `promise`
// workers, and computes a deterministic post-order topological ordering.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Promise, promise from "@std/concurrency/promise.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",
	canonicalize, exists, list, read_file, stat from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",

	Package, attach_packages, verify_file from "./attach.ms",
	embed_module_path, generate_embed_module from "./embed.ms",
	Manifest, find_enclosing_manifest, load_manifest from "./manifest.ms",
	read_manifest from "./package_manifest.ms",
	find_stdlib_root, resolve_stdlib_import, target_file from "./stdlib.ms",
	native_intrinsic_modules from "@natives/native_sigs.ms",
	Ast, NK_IMPORT_DECL, NK_MEMBER, ast_new from "@syntax/ast.ms",
	AstHeader, decode_ast_header, decode_ast_verified from "@syntax/ast_codec.ms",
	ManifestProblem, Module, ProjectGraph from "@syntax/graph.ms",
	INVALID_UTF8, lossy_utf8, utf8_invalid_at from "@syntax/lex_helpers.ms",
	parse from "@syntax/parser.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

type ParsedFile {
	id UInt32
	path, source String
	ast Ast
	read_error String
	cache_key String = ""
	from_cache, has_header Bool = false
	header AstHeader = AstHeader()
	raw_msmod Bytes = Bytes()
}

export type ModCacheConfig {
	mod_dir, compiler_id String = ""
	read_enabled, defer_ast_decode Bool = false
}

export type ModCacheLog {
	hits Int = 0
	hit_keys List[String] = []
	miss_keys List[String] = []
	miss_mod_indices List[Int] = []
	all_keys List[String] = []
	miss_intrinsic_specs List[List[String]] = []
	deferred_raw List[Bytes] = []
	deferred_headers List[AstHeader] = []
}

fn hex_nibble(n Int) UInt8 {
	if n < 10 { return (48 + n).to_uint8() or 48 }
	return (87 + n).to_uint8() or 97
}

// Content-addressed 32-hex `.msmod` key for one file's parsed `Ast`.
export fn ast_mod_cache_key(compiler_id, source &String) String {
	var b = BytesBuilder()
	b.append_bytes("ms1-ast-v1".view_bytes())
	b.append(0)

	cid_raw := compiler_id.view_bytes()
	b.append_uint32_le(cid_raw.length().to_uint32() or 0)
	b.append_bytes(cid_raw)
	b.append_bytes(source.view_bytes())

	digest := HashAlgorithm.Sha256.digest(b.build())
	var hex = BytesBuilder()

	for i in 0..16 {
		byte := digest.get(i.to_uint64_wrapping()).to_int()
		hex.append(hex_nibble(byte >> 4))
		hex.append(hex_nibble(byte & 15))
	}

	return hex.build().decode_utf8() or ""
}

fn existing_canon(path &String) String? {
	if not exists(path).get_or(false) { return null }
	return canonicalize(path).get_or(lexical_path(path).normalize().text)
}

fn fail_parse(id UInt32, path, msg String) ParsedFile! => ok(
	ParsedFile(id: id, path: path, source: "", ast: ast_new(), read_error: msg)
)

// A file that is not UTF-8: its text with U+FFFD in place of the bad bytes, and the one
// parse diagnostic at the first bad byte.
fn not_utf8_file(id UInt32, path String, data &Bytes, bad Int) ParsedFile {
	var ast = ast_new()
	at := bad.to_uint32() or 0
	ast.diags.append(
		Diagnostic(
			"parse", Span(id, at, at), INVALID_UTF8.clone(), code: "MS1000"
		)
	)
	return ParsedFile(
		id: id, path: path, source: lossy_utf8(data), ast: ast, read_error: ""
	)
}

export type ParsedStd {
	source String
	ast Ast
}

// Session-scoped cache of parsed `@std/*` modules (keyed by canonical path), avoiding
// repeated disk reads and parsing across LSP requests.
export type StdParseCache {
	entries Map[String, ParsedStd] = Map[String, ParsedStd]()
}

fn retag_ast_file(var ast &Ast, file_id UInt32) Void {
	for i in 1..ast.spans.length().to_int_wrapping() {
		ast.spans[i].file = file_id
	}

	for i in 0..ast.diags.length().to_int_wrapping() {
		ast.diags[i].span.file = file_id
		if ast.diags[i].has_fix {
			ast.diags[i].fix_span.file = file_id
		}
		for j in 0..ast.diags[i].notes.length().to_int_wrapping() {
			ast.diags[i].notes[j].span.file = file_id
		}
	}

	if not ast.name_spans.is_empty() {
		var updated = Map[UInt32, Span]()
		for entry in ast.name_spans.entries() {
			updated.add(entry.key, Span(file_id, entry.value.start, entry.value.end))
		}
		ast.name_spans = updated
	}

	if not ast.let_head_spans.is_empty() {
		var updated = Map[UInt32, Span]()
		for entry in ast.let_head_spans.entries() {
			updated.add(entry.key, Span(file_id, entry.value.start, entry.value.end))
		}
		ast.let_head_spans = updated
	}
}

fn load_cached_std_file(path &String, id UInt32, std_cache &StdParseCache) ParsedFile {
	hit := std_cache.entries.get(path)
	if hit == null {
		return ParsedFile(
			id: id, path: path.clone(), source: "", ast: parse(id, ""), read_error: ""
		)
	}

	var ast = hit.ast.clone()
	retag_ast_file(ast, id)
	return ParsedFile(
		id: id, path: path.clone(), source: hit.source.clone(), ast: ast, read_error: ""
	)
}

fn finish_parsed_module(
	pf ParsedFile, is_std, effective_defer Bool, var mod_log &ModCacheLog
) Module {
	m_id := pf.id
	m_path := pf.path.clone()
	m_src := pf.source.clone()
	hdr_copy := if effective_defer { pf.header.clone() } else { AstHeader() }
	has_deferred := effective_defer and not pf.raw_msmod.is_empty()

	if has_deferred {
		mod_log.deferred_headers.append(hdr_copy)
		mod_log.deferred_raw.append(pf.raw_msmod)
		return Module(
			id: m_id, path: m_path, source: m_src, ast: ast_new(), deps: List[UInt32](),
			spec_to_dep: Map[String, UInt32](), is_stdlib: is_std
		)
	}

	if effective_defer {
		mod_log.deferred_headers.append(hdr_copy)
		mod_log.deferred_raw.append(Bytes())
	}

	return Module(
		id: m_id, path: m_path, source: m_src, ast: pf.ast, deps: List[UInt32](),
		spec_to_dep: Map[String, UInt32](), is_stdlib: is_std
	)
}

fn collect_intrinsic_specs(ast &Ast, intrinsic_mods &Map[String, String]) List[String] {
	var out = List[String]()
	var seen = Set[String]()

	for ni in 1..ast.tags.length().to_int_wrapping() {
		if ast.tags[ni] != NK_MEMBER { continue }

		mname := ast.strings.get(ast.b[ni])
		spec := intrinsic_mods.get(mname)
		if spec == null or seen.contains(spec) { continue }

		seen.add(spec.clone())
		out.append(spec.clone())
	}

	return out
}

fn try_read_cached_msmod(mod_dir, key &String) Bytes? {
	if key.length() < 2 { return null }

	mod_path := lexical_path(mod_dir.clone()).join(
		[key.view(0, 2).clone(), f"{key}.msmod"]
	).text
	info_res := stat(mod_path, follow_links: false)
	if info_res.is_error() { return null }

	info := info_res.get()
	if not info.is_file() or info.size <= 0 { return null }

	cached_res := read_file(mod_path).wait()
	if cached_res.is_error() { return null }

	return cached_res.get()
}

fn parse_file_worker(
	id UInt32, path String, open_text &String?, mod_dir, compiler_id &String,
	read_enabled, defer_ast Bool
) ParsedFile! {
	if open_text != null {
		return ok(ParsedFile(
			id: id, path: path, source: open_text.clone(), ast: parse(id, open_text),
			read_error: ""
		))
	}

	raw_res := read_file(path).wait()

	if raw_res.is_error() {
		msg := f"cannot read {path}"
		return fail_parse(id, path, msg)
	}

	data := raw_res.get()
	bad := utf8_invalid_at(data)
	if bad < data.length().to_int_wrapping() {
		return ok(not_utf8_file(id, path, data, bad))
	}

	text := data.decode_utf8() or ""
	key := if not mod_dir.is_empty() and not compiler_id.is_empty() {
		ast_mod_cache_key(compiler_id, text)
	} else {
		""
	}

	if read_enabled {
		raw_bytes := try_read_cached_msmod(mod_dir, key)

		if raw_bytes != null {
			header := decode_ast_header(raw_bytes)

			if header != null {
				if defer_ast and not header.has_diags {
					return ok(ParsedFile(
						id: id, path: path, source: text, ast: ast_new(),
						read_error: "", cache_key: key, from_cache: true,
						has_header: true, header: header, raw_msmod: raw_bytes
					))
				}

				decoded := decode_ast_verified(raw_bytes, id, header)
				if decoded != null {
					return ok(ParsedFile(
						id: id, path: path, source: text, ast: decoded, read_error: "",
						cache_key: key, from_cache: true, has_header: true,
						header: header
					))
				}
			}
		}
	}

	ast := parse(id, text)
	return ok(ParsedFile(
		id: id, path: path, source: text, ast: ast, read_error: "", cache_key: key,
		from_cache: false
	))
}

fn collect_ms_files(dir_path &String, include_tests Bool, var out &List[String]) Void! {
	entries := list(dir_path)?
	var is_dir = Map[String, Bool]()
	for entry in entries {
		is_dir.add(entry.name.clone(), entry.directory)
	}

	var names = entries.map(entry => entry.name.clone())
	names.sort()

	for name in names {
		full := lexical_path(dir_path.clone()).join([name.clone()]).text

		if is_dir.get(name) or false {
			collect_ms_files(full, include_tests, out)?
		} else if (
			name.ends_with(".ms") and (include_tests or not name.ends_with("_test.ms"))
		) {
			out.append(canonicalize(full).get_or(lexical_path(full).normalize().text))
		}
	}
}

// What loading has learned about manifests: each by its file, the packages attached
// to the project, and the problems found attaching them.
type LoadState {
	manifests Map[String, Manifest]
	packages List[Package]
	errors List[ManifestProblem]
	embed_sources Map[String, String] = Map[String, String]()
}

// The manifest of `file` with the dependencies its packages add.
fn with_scope(manifest &Manifest, scope &Map[String, String]) Manifest {
	var scoped = manifest.clone()
	for entry in scope.entries() {
		scoped.deps.add(entry.key.clone(), entry.value.clone())
	}
	return scoped
}

fn relativize_to_cwd(path &String) String {
	cwd := working_directory().get_or("")
	if not cwd.is_empty() and path.starts_with(f"{cwd}/") {
		return path.slice(cwd.length() + 1, path.length())
	}

	return path.clone()
}

// The problem a manifest error is, placed where the error says: an error with a byte
// offset in its details names the entry, and any other starts at the file.
fn manifest_problem(file &String, why &Error) ManifestProblem {
	offset := why.details.get("offset")
	reason := why.details.get("reason")
	if offset == null or reason == null {
		return ManifestProblem(file.clone(), why.message.clone(), 0)
	}

	entry_prefix := "project entry must be an existing regular file; create "
	entry_suffix := " or fix entry in [project]"

	if (
		reason.starts_with(entry_prefix) and reason.ends_with(entry_suffix)
		and reason.length() > entry_prefix.length() + entry_suffix.length()
	) {
		entry_path := reason.slice(
			entry_prefix.length(), reason.length() - entry_suffix.length()
		)

		if not exists(entry_path).get_or(false) {
			shown := relativize_to_cwd(entry_path)
			return ManifestProblem(
				file.clone(),
				f"path does not exist: {shown}; this path comes from ms.toml, so create it or correct the value there",
				offset.parse_int() or 0,
			)
		}
	}

	return ManifestProblem(file.clone(), reason.clone(), offset.parse_int() or 0)
}

// Attaches the packages the project of `file` reaches and records a manifest for the
// project and each package.
fn attach_project(file &String, var state &LoadState) Void {
	project := read_manifest(file)

	if project.is_error() {
		state.errors.append(manifest_problem(file, project.err()))
		return
	}

	attached := attach_packages(project.get())

	if attached.is_error() {
		state.errors.append(
			ManifestProblem(file.clone(), attached.err().message.clone(), 0)
		)
		return
	}

	for entry in attached.get().scopes.entries() {
		loaded := load_manifest(entry.key.clone())
		if loaded.is_error() { continue }

		state.manifests.add(entry.key.clone(), with_scope(loaded.get(), entry.value))
	}

	state.packages.extend(attached.get().packages.clone())
}

// The problem with a file of an attached package that does not match the lock, or null.
fn package_problem(packages &List[Package], path, source &String) String? {
	for package in packages {
		if not path.starts_with(f"{package.root}/") { continue }

		relative := path.slice(package.root.length() + 1, path.length())
		checked := verify_file(package.clone(), relative, source.to_bytes())
		if checked.is_error() { return checked.err().message.clone() }
	}

	return null
}

fn manifest_for_file(file_path &String, var state &LoadState) Manifest? {
	mpath := find_enclosing_manifest(lexical_path(file_path).dirname().text)
	if mpath == null { return null }

	cached := state.manifests.get(mpath)
	if cached != null { return cached.clone() }

	attach_project(mpath, state)

	attached := state.manifests.get(mpath)
	if attached != null { return attached.clone() }

	if m := load_manifest(mpath) {
		state.manifests.add(mpath, m.clone())
		return m
	}

	return null
}

fn resolve_import_spec(
	from_path, spec, stdlib_root &String, var state &LoadState
) String? {
	if spec.starts_with("@std/") {
		if stdlib_root.is_empty() { return null }
		return resolve_stdlib_import(stdlib_root, spec)
	}

	if spec.starts_with("./") or spec.starts_with("../") {
		return existing_canon(target_file(
			lexical_path(
				lexical_path(
					lexical_path(from_path).dirname().text
				).join([spec.clone()]).text
			).normalize().text
		))
	}
	if not spec.starts_with("@") { return null }

	slash := spec.find_char(c => c == "/")
	m := manifest_for_file(from_path, state)
	if m == null { return null }

	if slash == null {
		embed_dir := m.embeds.get(spec)

		if embed_dir != null {
			vpath := embed_module_path(m.root_dir, spec)

			if state.embed_sources.get(vpath) == null {
				gen := generate_embed_module(spec, embed_dir)

				if gen.is_error() {
					state.errors.append(ManifestProblem(
						m.manifest_path.clone(), gen.err().message.clone(), 0
					))
					state.embed_sources.add(vpath.clone(), "")
				} else {
					state.embed_sources.add(vpath.clone(), gen.get())
				}
			}

			return vpath
		}

		dep_target := m.deps.get(spec)
		if dep_target == null { return null }

		return existing_canon(target_file(dep_target.clone()))
	}

	dep_root := m.deps.get(spec.slice(0, slash))
	if dep_root == null { return null }

	rest := spec.slice(slash + 1, spec.length())
	dm := manifest_for_file(
		lexical_path(dep_root.clone()).join(["ms.toml"]).text, state
	)
	dep_src := dep_source_dir(dm)
	in_src := existing_canon(target_file(
		lexical_path(
			lexical_path(dep_root.clone()).join(
				[dep_src, rest.clone()]
			).text
		).normalize().text
	))
	if in_src != null { return in_src }

	return existing_canon(target_file(
		lexical_path(
			lexical_path(dep_root.clone()).join([rest]).text
		).normalize().text
	))
}

fn dep_source_dir(dm &Manifest?) String {
	if dm == null or dm.source.is_empty() { return "src" }
	return dm.source.clone()
}

fn collect_manifest_seeds(
	manifest &Manifest, include_tests Bool, var seeds &List[String]
) Void! {
	if manifest.is_workspace {
		for mpath in manifest.workspace_members {
			if exists(mpath).get_or(false) {
				collect_manifest_seeds(load_manifest(mpath)?, include_tests, seeds)?
			}
		}
		return ok()
	}

	if not include_tests {
		entry := existing_canon(
			lexical_path(
				lexical_path(manifest.root_dir.clone()).join(
					[manifest.entry.clone()]
				).text
			).normalize().text
		)

		if entry != null {
			seeds.append(entry)
			return ok()
		}
	}

	src_dir := lexical_path(
		lexical_path(manifest.root_dir.clone()).join(
			[manifest.source.clone()]
		).text
	).normalize().text
	if exists(src_dir).get_or(false) {
		collect_ms_files(src_dir, include_tests, seeds)?
	}

	if include_tests {
		root_test := existing_canon(
			lexical_path(
				lexical_path(manifest.root_dir.clone()).join(
					["test.ms"]
				).text
			).normalize().text
		)
		if root_test != null and not seeds.contains(root_test) {
			seeds.append(root_test)
		}
	}
}

fn topo_visit(
	u Int, modules &List[Module], var seen &List[Bool], var order &List[UInt32]
) Void {
	seen[u.to_uint64_wrapping()] = true

	for dep_id in modules[u].deps {
		v := dep_id.to_int()
		if not seen[v] { topo_visit(v, modules, seen, order) }
	}

	order.append(u.to_uint32() or 0)
}

// The packages the project of `target_path` attaches; none when it has no manifest or
// its packages cannot be attached (loading reports that).
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn attached_packages(target_path &String) List[Package] {
	canon := canonicalize(target_path).get_or(
		lexical_path(target_path).normalize().text
	)
	manifest := if canon.ends_with("ms.toml") {
		canon.clone()
	} else {
		find_enclosing_manifest(lexical_path(canon).dirname().text) or ""
	}
	if manifest.is_empty() { return [] }

	project := read_manifest(manifest)
	if project.is_error() { return [] }

	attached := attach_packages(project.get())
	if attached.is_error() { return [] }

	return attached.get().packages.clone()
}

export fn load_project(target_path &String) ProjectGraph! {
	var unused = StdParseCache()
	var unused_log = ModCacheLog()
	return load_project_opts(
		target_path, false, Map[String, String](), unused, false, ModCacheConfig(),
		unused_log, List[String]()
	)
}

// Loads `target_path` with its tests, and the files in `more_roots` as further roots of
// the same program (`ms test a_test.ms b_test.ms`).
export fn load_project_files_with_tests(
	target_path &String, more_roots &List[String]
) ProjectGraph! {
	var unused = StdParseCache()
	var unused_log = ModCacheLog()
	return load_project_opts(
		target_path, true, Map[String, String](), unused, false, ModCacheConfig(),
		unused_log, more_roots
	)
}

export fn load_project_with_tests(target_path &String) ProjectGraph! {
	var unused = StdParseCache()
	var unused_log = ModCacheLog()
	return load_project_opts(
		target_path, true, Map[String, String](), unused, false, ModCacheConfig(),
		unused_log, List[String]()
	)
}

// Loads a project reusing decoded `.msmod` ASTs from `mod_cfg.mod_dir` when available
// and recording hits/misses in `mod_log` for the caller to verify, store, and prune.
export fn load_project_cached(
	target_path &String, include_tests Bool, mod_cfg &ModCacheConfig,
	var mod_log &ModCacheLog
) ProjectGraph! {
	var unused = StdParseCache()
	return load_project_opts(
		target_path, include_tests, Map[String, String](), unused, false, mod_cfg,
		mod_log, List[String]()
	)
}

// Loads the project as `load_project` does, but a file named in `overlay` (by canonical
// path) takes its text from there instead of the disk: the unsaved documents of an
// editor.
export fn load_project_overlay(
	target_path &String, overlay &Map[String, String]
) ProjectGraph! {
	var unused = StdParseCache()
	var unused_log = ModCacheLog()
	return load_project_opts(
		target_path, false, overlay, unused, false, ModCacheConfig(), unused_log,
		List[String]()
	)
}

// Like `load_project_overlay`, reusing and populating `std_cache` for disk-backed
// `@std/*` modules so repeated LSP analyses do not re-read or re-parse the standard
// library.
export fn load_project_overlay_cached(
	target_path &String, overlay &Map[String, String], var std_cache &StdParseCache
) ProjectGraph! {
	var unused_log = ModCacheLog()
	return load_project_opts(
		target_path, false, overlay, std_cache, true, ModCacheConfig(), unused_log,
		List[String]()
	)
}

fn is_under_stdlib(path, stdlib_root &String) Bool {
	if stdlib_root.is_empty() or not path.starts_with(stdlib_root) { return false }
	if path.length() == stdlib_root.length() { return true }

	sep := path.view_bytes().get(stdlib_root.length()).to_int()
	return sep == 47 or sep == 92
}

fn load_project_opts(
	target_path &String, include_tests Bool, overlay &Map[String, String],
	var std_cache &StdParseCache, use_std_cache Bool, mod_cfg &ModCacheConfig,
	var mod_log &ModCacheLog, more_roots &List[String]
) ProjectGraph! {
	canon := canonicalize(target_path).get_or(
		lexical_path(target_path).normalize().text
	)
	var seeds = List[String]()

	if canon.ends_with("ms.toml") {
		collect_manifest_seeds(load_manifest(canon)?, include_tests, seeds)?
	} else if exists(lexical_path(canon.clone()).join(["ms.toml"]).text).get_or(false) {
		collect_manifest_seeds(
			load_manifest(lexical_path(canon.clone()).join(["ms.toml"]).text)?,
			include_tests, seeds
		)?
	} else {
		seeds.append(canon.clone())
	}

	// More files named beside the first (`ms test a_test.ms b_test.ms`) join the
	// program.
	for extra in more_roots {
		seeds.append(canonicalize(extra).get_or(lexical_path(extra).normalize().text))
	}

	stdlib_root := find_stdlib_root(lexical_path(canon).dirname().text) or ""

	// The test entry calls the runtime's test runner, so a test build loads it with the
	// project, and a `bench` block is timed by the bench driver.
	if include_tests and not stdlib_root.is_empty() {
		for spec in ["@std/internal/test/runner.ms", "@std/test/bench.ms"] {
			driver := resolve_stdlib_import(stdlib_root, spec)
			if driver != null { seeds.append(driver) }
		}
	}

	// The prelude's methods on built-in types (`String.capitalize`, `List.to_set`) are
	// declared in the bundled core and collections modules, so every program loads
	// them.
	if not stdlib_root.is_empty() {
		for spec in [
			"@std/core/string.ms", "@std/core.ms", "@std/collections/collections.ms"
		] {
			prelude := resolve_stdlib_import(stdlib_root, spec)
			if prelude != null { seeds.append(prelude) }
		}
	}

	var state = LoadState(Map[String, Manifest](), [], [])
	if canon.ends_with("ms.toml") { attach_project(canon, state) }

	var path_to_id = Map[String, UInt32]()
	var modules = List[Module]()
	var raw_deps = List[List[String]]()
	var raw_specs = List[List[String]]()
	var diags = List[String]()
	var bad_files = Map[String, String]()
	var wave = List[String]()

	for s in seeds {
		if path_to_id.get(s) == null {
			path_to_id.add(s.clone(), path_to_id.length().to_uint32() or 0)
			wave.append(s)
		}
	}

	intrinsic_mods := native_intrinsic_modules()
	effective_defer := mod_cfg.defer_ast_decode and not use_std_cache

	while not wave.is_empty() {
		var tasks = List[Promise[ParsedFile]]()
		var slot_task = List[Int]()
		var task_cacheable = List[Bool]()

		for p in wave {
			id := path_to_id.get(p) or 0
			embed_src := state.embed_sources.get(p)
			overlay_src := overlay.get(p)
			open_text String? := if embed_src != null {
				embed_src.clone()
			} else if overlay_src != null {
				overlay_src.clone()
			} else {
				null
			}
			cacheable := (
				use_std_cache and open_text == null and is_under_stdlib(p, stdlib_root)
			)

			if cacheable and std_cache.entries.get(p) != null {
				slot_task.append(-1)
				continue
			}

			p_copy := p.clone()
			mc_dir := mod_cfg.mod_dir.clone()
			mc_cid := mod_cfg.compiler_id.clone()
			mc_read := mod_cfg.read_enabled
			mc_defer := effective_defer and not cacheable
			slot_task.append(tasks.length().to_int_wrapping())
			tasks.append(promise(
				() => parse_file_worker(
					id, p_copy.clone(),
					if open_text != null { open_text.clone() } else { null },
					mc_dir.clone(), mc_cid.clone(), mc_read, mc_defer
				)
			))
			task_cacheable.append(cacheable)
		}

		var next_wave = List[String]()

		for wi in 0..wave.length().to_int_wrapping() {
			ti := slot_task[wi]
			var pf = if ti >= 0 {
				tasks[ti].wait()?
			} else {
				load_cached_std_file(wave[wi], path_to_id.get(wave[wi]) or 0, std_cache)
			}
			if (
				ti >= 0 and task_cacheable[ti] and pf.read_error.is_empty()
				and pf.raw_msmod.is_empty()
			) {
				std_cache.entries.add(
					pf.path.clone(),
					ParsedStd(source: pf.source.clone(), ast: pf.ast.clone())
				)
			}
			if not pf.read_error.is_empty() {
				diags.append(pf.read_error.clone())
			}

			has_parse_diags := if pf.has_header {
				pf.header.has_diags
			} else {
				not pf.ast.diags.is_empty()
			}
			if has_parse_diags {
				for d in pf.ast.diags {
					diags.append(f"{pf.path}:{d.span.start}: {d.message}")
				}
			}

			var deps = List[String]()
			var specs = List[String]()
			problem := package_problem(state.packages, pf.path, pf.source)
			if problem != null {
				bad_files.add(pf.path.clone(), problem.clone())
			}

			if not has_parse_diags {
				imp_paths := if pf.has_header {
					pf.header.import_paths.clone()
				} else {
					pf.ast.import_paths()
				}

				for spec in imp_paths {
					target := resolve_import_spec(pf.path, spec, stdlib_root, state)

					if target == null {
						diags.append(f"{pf.path}: cannot resolve import `{spec}`")
					} else {
						specs.append(spec.clone())
						deps.append(target.clone())

						if path_to_id.get(target) == null {
							path_to_id.add(
								target.clone(), path_to_id.length().to_uint32() or 0
							)
							next_wave.append(target)
						}
					}
				}
			}

			is_std := not stdlib_root.is_empty() and pf.path.starts_with(stdlib_root)
			is_cache_miss := (
				not pf.cache_key.is_empty() and pf.read_error.is_empty()
				and not pf.from_cache
			)
			need_intrinsics := (
				(not is_std and not stdlib_root.is_empty()) or is_cache_miss
			)
			mod_intrinsics := if not need_intrinsics {
				List[String]()
			} else if pf.has_header {
				pf.header.intrinsic_specs.clone()
			} else {
				collect_intrinsic_specs(pf.ast, intrinsic_mods)
			}

			// Intrinsic methods whose result type lives in a stdlib module (declared in
			// `native_intrinsic_modules()`) load that module from the parsed AST.
			if not is_std and not stdlib_root.is_empty() {
				for spec in mod_intrinsics {
					target := resolve_stdlib_import(stdlib_root, spec)

					if target != null and path_to_id.get(target) == null {
						path_to_id.add(
							target.clone(), path_to_id.length().to_uint32() or 0
						)
						next_wave.append(target)
					}
				}
			}

			mod_idx := modules.length()

			if not pf.cache_key.is_empty() and pf.read_error.is_empty() {
				mod_log.all_keys.append(pf.cache_key.clone())

				if pf.from_cache {
					mod_log.hits += 1
					mod_log.hit_keys.append(pf.cache_key.clone())
				} else {
					mod_log.miss_keys.append(pf.cache_key.clone())
					mod_log.miss_mod_indices.append(mod_idx.to_int_wrapping())
					mod_log.miss_intrinsic_specs.append(mod_intrinsics)
				}
			}

			modules.append(finish_parsed_module(pf, is_std, effective_defer, mod_log))
			raw_deps.append(deps)
			raw_specs.append(specs)
		}

		wave = next_wave
	}

	for i in 0..modules.length().to_int_wrapping() {
		var dep_ids = List[UInt32]()
		var smap = Map[String, UInt32]()

		for j in 0..raw_deps[i].length().to_int_wrapping() {
			did := path_to_id.get(raw_deps[i][j])

			if did != null {
				dep_ids.append(did)
				smap.add(raw_specs[i][j].clone(), did)
			}
		}

		modules[i].deps = dep_ids
		modules[i].spec_to_dep = smap
	}

	// A package file that differs from the lock is reported where it is imported.
	for bad in bad_files.entries() {
		target := path_to_id.get(bad.key)
		if target == null { continue }

		for mi in 0..modules.length().to_int_wrapping() {
			if not modules[mi].deps.contains(target) { continue }

			if (
				effective_defer and mi < mod_log.deferred_raw.length().to_int_wrapping()
				and not mod_log.deferred_raw[mi].is_empty()
			) {
				raw_b := mod_log.deferred_raw.replace(mi.to_uint64_wrapping(), Bytes())
				dec := decode_ast_verified(
					raw_b, modules[mi].id, mod_log.deferred_headers[mi]
				)
				modules[mi].ast = dec or parse(modules[mi].id, modules[mi].source)
			}

			offset := find_import_span_for_dep(modules[mi], target).to_int()
			state.errors.append(
				ManifestProblem(
					modules[mi].path.clone(), bad.value.clone(), offset
				)
			)
		}
	}

	if effective_defer and not mod_log.deferred_raw.any(b => not b.is_empty()) {
		mod_log.deferred_raw = []
		mod_log.deferred_headers = []
	}

	var seen = modules.map(m => false)
	var topo_order = List[UInt32]()
	for i in 0..modules.length().to_int_wrapping() {
		if not seen[i] { topo_visit(i, modules, seen, topo_order) }
	}

	var stdlib_sources = Map[String, String]()

	if not stdlib_root.is_empty() {
		for rel in ["core/intrinsics.ms", "collections/ordering.ms"] {
			if raw := read_file(
				lexical_path(stdlib_root.clone()).join(
					[rel.clone()]
				).text
			).wait() {
				text := raw.decode_utf8() or ""
				if not text.is_empty() { stdlib_sources[rel.clone()] = text }
			}
		}
	}

	return ok(ProjectGraph(
		modules: modules, topo_order: topo_order, path_to_id: path_to_id, diags: diags,
		stdlib_root: stdlib_root, source_root: source_root_of(canon, more_roots),
		problems: state.errors.clone(), stdlib_sources: stdlib_sources
	))
}

// The directory a program's file names are relative to: the project directory of a
// manifest, or of the manifest that governs the file, else the file's directory. Files
// named beside the first widen it until it holds them all.
fn manifest_dir_above(start &String) String? {
	found := find_enclosing_manifest(start)
	if found == null { return null }

	return lexical_path(found).dirname().text
}

fn source_root_of(canon &String, more_roots &List[String]) String {
	var root = if canon.ends_with("ms.toml") {
		lexical_path(canon).dirname().text
	} else if exists(lexical_path(canon.clone()).join(["ms.toml"]).text).get_or(false) {
		canon.clone()
	} else {
		manifest_dir_above(lexical_path(canon).dirname().text) or lexical_path(canon).dirname().text
	}

	for extra in more_roots {
		here := lexical_path(
			canonicalize(extra).get_or(lexical_path(extra).normalize().text)
		).dirname().text

		while not is_under_stdlib(here, root) {
			parent := lexical_path(root).dirname().text
			if parent == root or parent.is_empty() { break }

			root = parent
		}
	}

	return root
}

fn spec_basename(spec &String) String {
	bytes := spec.view_bytes()
	var last_slash = -1
	for i in 0..bytes.length().to_int_wrapping() {
		if bytes.get(i.to_uint64_wrapping()) == 47 { last_slash = i }
	}
	if last_slash >= 0 and last_slash + 1 < bytes.length().to_int_wrapping() {
		return spec.view((last_slash + 1).to_uint64_wrapping(), bytes.length()).clone()
	}

	return spec.clone()
}

// The first part of `spec`, written from the importing file's directory, that does
// not exist, as C words it: relative to the working directory when it lies inside,
// otherwise absolute.
fn looked_for(importer, spec &String) String {
	full := lexical_path(
		lexical_path(lexical_path(importer).dirname().text).join(
			[spec.clone()]
		).text
	).normalize().text
	var reached = if full.starts_with("/") { "/" } else { "" }
	var missing = full.clone()

	for part in full.split("/") {
		if part.is_empty() { continue }

		reached = if reached.is_empty() or reached == "/" {
			f"{reached}{part}"
		} else {
			f"{reached}/{part}"
		}

		if not exists(reached).get_or(false) {
			missing = reached.clone()
			break
		}
	}

	return relativize_to_cwd(missing)
}

fn unresolved_import_message(importer, spec &String) String {
	if spec.starts_with("@") {
		slash := spec.find_char(c => c == "/")
		if slash == null {
			return f"unknown import alias {spec}; this project declares none, so add one under [aliases] in ms.toml, e.g. \"@lib\" = \"./src/lib\" (use @std/... for the standard library)"
		}

		alias := spec.slice(0, slash)
		return f"unknown import alias {alias}; this project declares none, so add one under [aliases] in ms.toml, e.g. \"@lib\" = \"./src/lib\" (use @std/... for the standard library)"
	}

	if not spec.starts_with("./") and not spec.starts_with("../") {
		return "imports require a relative path or alias; write \"./data.ms\" for a file next to this one, \"@std/name.ms\" for the standard library, or declare an alias under [aliases] in ms.toml"
	}

	base := looked_for(importer, spec)
	return f"cannot find module {spec} (looked for {base}); check the spelling, make sure the file exists, and that the path is relative to the importing file"
}

fn find_import_span_for_dep(mod &Module, dep_id UInt32) UInt32 {
	for decl in mod.ast.decls {
		if mod.ast.tag(decl) != NK_IMPORT_DECL { continue }

		ex := mod.ast.lhs(decl).to_int()
		if ex >= mod.ast.extra.length().to_int_wrapping() { continue }

		groups := mod.ast.extra[ex].to_int()
		var cursor = ex + 1

		for _g in 0..groups {
			if cursor + 1 >= mod.ast.extra.length().to_int_wrapping() { break }

			path_id := mod.ast.extra[cursor]
			nc := mod.ast.extra[cursor + 1].to_int()
			cursor += 2 + nc * 2
			if path_id == 0 { continue }

			spec := mod.ast.strings.get(path_id).clone()
			d := mod.spec_to_dep.get(spec)
			if d != null and d == dep_id {
				return mod.ast.span(decl).start
			}
		}
	}

	return 0
}

fn dfs_cycles(
	u Int, graph &ProjectGraph, var state, stack &List[Int], var out &List[Diagnostic]
) Bool {
	state[u.to_uint64_wrapping()] = 1
	stack.append(u)

	for dep_u in graph.modules[u].deps {
		v := dep_u.to_int()
		if v < 0 or v >= graph.modules.length().to_int_wrapping() { continue }
		if graph.modules[v].is_stdlib { continue }

		if state[v] == 1 {
			var first = 0
			while first < stack.length().to_int_wrapping() and stack[first] != v {
				first += 1
			}

			var chain = ""

			for k in first..stack.length().to_int_wrapping() {
				nm := spec_basename(graph.modules[stack[k]].path)
				chain = f"{chain}{nm} -> "
			}

			vname := spec_basename(graph.modules[v].path)
			chain = f"{chain}{vname}"

			off := find_import_span_for_dep(graph.modules[u], dep_u)
			out.append(Diagnostic(
				"resolution",
				Span(graph.modules[u].id, off, off),
				f"cyclic module dependency {chain}; modules cannot import each other in a loop, so move the shared declarations into a third module that both import",
				code: "MS2002",
			))
			void stack.pop()
			state[u.to_uint64_wrapping()] = 2
			return true
		}

		if state[v] == 0 {
			if dfs_cycles(v, graph, state, stack, out) {
				void stack.pop()
				state[u.to_uint64_wrapping()] = 2
				return true
			}
		}
	}

	void stack.pop()
	state[u.to_uint64_wrapping()] = 2
	return false
}

export fn collect_graph_diags(graph &ProjectGraph) List[Diagnostic] {
	var out = List[Diagnostic]()

	// C stops loading at the first module it cannot find, so only that import is
	// reported.
	var unresolved = false

	for problem in graph.problems {
		for m in graph.modules {
			if m.path != problem.file { continue }

			out.append(Diagnostic(
				"resolution",
				Span(
					m.id, problem.offset.to_uint32() or 0,
					problem.offset.to_uint32() or 0
				),
				problem.message.clone(),
				code: "MS2002",
			))
		}
	}

	for m in graph.modules {
		if m.source.is_empty() and m.ast.diags.is_empty() {
			read_msg := f"cannot read {m.path}"
			for raw in graph.diags {
				if raw == read_msg {
					out.append(Diagnostic(
						"resolution", Span(m.id, 0, 0), raw.clone(), code: "MS2002"
					))
				}
			}
		}

		if not m.ast.diags.is_empty() {
			out.append_all(m.ast.diags.clone())
			continue
		}

		var reported_specs = Map[String, Bool]()

		for decl in m.ast.decls {
			if m.ast.tag(decl) != NK_IMPORT_DECL { continue }

			ex := m.ast.lhs(decl).to_int()
			if ex >= m.ast.extra.length().to_int_wrapping() { continue }

			groups := m.ast.extra[ex].to_int()
			var cursor = ex + 1

			for _g in 0..groups {
				if cursor + 1 >= m.ast.extra.length().to_int_wrapping() { break }

				path_id := m.ast.extra[cursor]
				name_count := m.ast.extra[cursor + 1].to_int()
				cursor += 2 + name_count * 2
				if path_id == 0 { continue }

				spec := m.ast.strings.get(path_id).clone()
				if spec.starts_with("@std/") { continue }
				if m.spec_to_dep.get(spec) != null { continue }
				if unresolved or reported_specs.contains(spec) { continue }

				reported_specs[spec.clone()] = true
				unresolved = true

				sp := m.ast.span(decl)
				out.append(Diagnostic(
					"resolution", Span(m.id, sp.start, sp.start),
					unresolved_import_message(m.path, spec), code: "MS2002"
				))
			}
		}
	}

	if out.is_empty() {
		var state = graph.modules.map(_m => 0)
		var stack = List[Int]()
		for i in 0..graph.modules.length().to_int_wrapping() {
			if not graph.modules[i].is_stdlib and state[i] == 0 {
				if dfs_cycles(i, graph, state, stack, out) { break }
			}
		}
	}

	return out
}

fn dfs_has_cycle(u Int, graph &ProjectGraph, var state &List[Int]) Bool {
	state[u.to_uint64_wrapping()] = 1

	for dep_u in graph.modules[u].deps {
		v := dep_u.to_int()
		if v < 0 or v >= graph.modules.length().to_int_wrapping() { continue }
		if graph.modules[v].is_stdlib { continue }
		if state[v] == 1 { return true }
		if state[v] == 0 and dfs_has_cycle(v, graph, state) { return true }
	}

	state[u.to_uint64_wrapping()] = 2
	return false
}

// Pure `m.deps` cycle check matching `dfs_cycles`'s exact `is_stdlib` filtering,
// without touching any `m.ast`.
export fn has_module_cycle(graph &ProjectGraph) Bool {
	var state = graph.modules.map(_m => 0)
	for i in 0..graph.modules.length().to_int_wrapping() {
		if not graph.modules[i].is_stdlib and state[i] == 0 {
			if dfs_has_cycle(i, graph, state) { return true }
		}
	}
	return false
}

type HydrateItem {
	mod_idx Int
	file_id UInt32
	raw Bytes
	header AstHeader
}

type HydrateBatchOut {
	mod_indices List[Int]
	asts List[Ast]
	ok_flags List[Bool]
}

fn hydrate_batch(items &List[HydrateItem]) HydrateBatchOut {
	var mod_indices = List[Int](reserve: items.length())
	var asts = List[Ast](reserve: items.length())
	var ok_flags = List[Bool](reserve: items.length())

	for item in items {
		dec := decode_ast_verified(item.raw, item.file_id, item.header)
		mod_indices.append(item.mod_idx)

		if dec != null {
			asts.append(dec)
			ok_flags.append(true)
		} else {
			asts.append(ast_new())
			ok_flags.append(false)
		}
	}

	return HydrateBatchOut(mod_indices: mod_indices, asts: asts, ok_flags: ok_flags)
}

fn apply_hydrated_batch(var graph &ProjectGraph, var batch &HydrateBatchOut) Void {
	for k in 0..batch.mod_indices.length().to_int_wrapping() {
		mi := batch.mod_indices[k]

		if batch.ok_flags[k] {
			graph.modules[mi].ast = batch.asts.replace(
				k.to_uint64_wrapping(), ast_new()
			)
		} else {
			graph.modules[mi].ast = parse(
				graph.modules[mi].id, graph.modules[mi].source
			)
		}
	}
}

// Decodes all non-empty deferred `.msmod` v3 payloads into `graph.modules[mi].ast`
// in parallel without re-hashing SHA-256, clearing `deferred_raw` as it consumes it.
// Returns `true` if any deferred module was hydrated.
export fn hydrate_deferred_asts(
	var graph &ProjectGraph, var deferred_raw &List[Bytes],
	deferred_headers &List[AstHeader], max_workers Int = 8
) Bool {
	var pending = List[Int]()
	limit := if deferred_raw.length() < graph.modules.length() {
		deferred_raw.length()
	} else {
		graph.modules.length()
	}
	for mi in 0..limit {
		if not deferred_raw[mi].is_empty() {
			pending.append(mi.to_int_wrapping())
		}
	}

	if pending.is_empty() {
		deferred_raw = []
		return false
	}

	var workers = max_workers
	if workers < 1 { workers = 1 }
	if workers > 8 { workers = 8 }

	cap := pending.length() / 4
	if workers > cap.to_int_wrapping() { workers = cap.to_int_wrapping() }

	if workers <= 1 or pending.length() < 8 {
		for mi in pending {
			raw_b := deferred_raw.replace(mi.to_uint64_wrapping(), Bytes())
			hdr := if mi < deferred_headers.length().to_int_wrapping() {
				deferred_headers[mi].clone()
			} else {
				AstHeader()
			}
			dec := decode_ast_verified(raw_b, graph.modules[mi].id, hdr)
			graph.modules[mi].ast = (
				dec or parse(graph.modules[mi].id, graph.modules[mi].source)
			)
		}

		deferred_raw = []
		return true
	}

	var tasks = List[Promise[HydrateBatchOut]]()
	var task_indices = List[List[Int]]()

	for w in 1..workers {
		var batch_items = List[HydrateItem]()
		var w_indices = List[Int]()
		var k = w

		while k < pending.length().to_int_wrapping() {
			mi := pending[k]
			raw_b := deferred_raw.replace(mi.to_uint64_wrapping(), Bytes())
			hdr := if mi < deferred_headers.length().to_int_wrapping() {
				deferred_headers[mi].clone()
			} else {
				AstHeader()
			}
			batch_items.append(HydrateItem(
				mod_idx: mi, file_id: graph.modules[mi].id, raw: raw_b, header: hdr
			))
			w_indices.append(mi)
			k += workers
		}

		if batch_items.is_empty() { continue }

		task_indices.append(w_indices)
		tasks.append(promise(() => ok(hydrate_batch(batch_items))))
	}

	var local_k = 0

	while local_k < pending.length().to_int_wrapping() {
		mi := pending[local_k]
		raw_b := deferred_raw.replace(mi.to_uint64_wrapping(), Bytes())
		hdr := if mi < deferred_headers.length().to_int_wrapping() {
			deferred_headers[mi].clone()
		} else {
			AstHeader()
		}
		dec := decode_ast_verified(raw_b, graph.modules[mi].id, hdr)
		graph.modules[mi].ast = (
			dec or parse(graph.modules[mi].id, graph.modules[mi].source)
		)
		local_k += workers
	}

	for wi in 0..tasks.length().to_int_wrapping() {
		waited := tasks[wi].wait()

		if waited.is_ok() {
			var batch_out = waited.get()
			apply_hydrated_batch(graph, batch_out)
		} else {
			for mi in task_indices[wi] {
				graph.modules[mi].ast = parse(
					graph.modules[mi].id, graph.modules[mi].source
				)
			}
		}
	}

	deferred_raw = []
	return true
}
