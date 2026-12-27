// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// Project manifest (ms.toml) loading, stdlib discovery, import resolution, and
// topological module ordering via @std/collections/graph.ms.
import (
	topo_sort from "@std/collections/graph.ms",
	TomlValue, parse as parse_toml from "@std/data/toml.ms",
	env_vars from "@std/os/env.ms",
	canonicalize, exists, read_file, stat from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",

	Module from "./ast.ms",
	DiagBag, Span from "./diag.ms",
	parse from "./parser.ms",
)

export type ProjectConfig {
	root, name, entry String
	deps Map[String, String]
	stdlib_dir String
}

export type LoadedProgram {
	config ProjectConfig
	modules List[Module]
	sources Map[String, String]
	order List[UInt32]
	entry_idx UInt32
}

fn find_stdlib_dir(start_dir &String) String {
	env_std := env_vars().get_or(Map[String, String]()).get("MS_STDLIB_DIR")
	if env_std != null and not env_std.is_empty() { return env_std.clone() }

	var cur = canonicalize(start_dir).get_or(start_dir.clone())

	while true {
		cand := lexical_path(cur).join(["src", "stdlib"]).text
		if exists(lexical_path(cand).join(["bytes.ms"]).text).get_or(false) {
			return cand
		}

		parent := lexical_path(cur).dirname().text
		if parent == cur or parent.is_empty() { break }

		cur = parent
	}

	return ""
}

fn read_text(path &String) String? {
	res := read_file(path).wait()
	if res.is_error() { return null }

	return res.get().decode_utf8()
}

fn toml_table(v &TomlValue) Map[String, TomlValue]? {
	return match v {
		TableValue(m) => m.clone()
		_ => null
	}
}

fn toml_str(v &TomlValue) String? {
	return match v {
		StringValue(s) => s.clone()
		_ => null
	}
}

export fn load_config(input_path &String, var diags &DiagBag) ProjectConfig {
	abs := canonicalize(input_path).get_or(input_path.clone())
	var is_dir = false
	if info := stat(abs) { is_dir = info.is_directory() }

	manifest_path := if is_dir {
		lexical_path(abs).join(["ms.toml"]).text
	} else if abs.ends_with("ms.toml") {
		abs.clone()
	} else {
		""
	}

	if manifest_path.is_empty() {
		dir := lexical_path(abs).dirname().text
		return ProjectConfig(
			root: dir.clone(), name: lexical_path(abs).basename().clone(), entry: abs,
			deps: Map[String, String](), stdlib_dir: find_stdlib_dir(dir)
		)
	}

	root := lexical_path(manifest_path).dirname().text
	text := read_text(manifest_path) or ""
	var name = lexical_path(root).basename().clone()
	var entry = lexical_path(root).join(["src", "main.ms"]).text
	var deps = Map[String, String]()

	if not text.is_empty() {
		if parsed := parse_toml(text) {
			top := toml_table(parsed)

			if top != null {
				proj_v := top.get("project")

				if proj_v != null {
					proj := toml_table(proj_v)

					if proj != null {
						nv := proj.get("name")

						if nv != null {
							ns := toml_str(nv)
							if ns != null { name = ns }
						}

						ev := proj.get("entry")

						if ev != null {
							es := toml_str(ev)
							if es != null {
								entry = lexical_path(root).join([es]).text
							}
						}
					}
				}

				dep_v := top.get("dependencies")

				if dep_v != null {
					tbl := toml_table(dep_v)

					if tbl != null {
						for entry_item in tbl.entries() {
							dt := toml_table(entry_item.value)

							if dt != null {
								pv := dt.get("path")

								if pv != null {
									ps := toml_str(pv)

									if ps != null {
										dep_root := lexical_path(root).join([ps]).text
										deps.add(
											entry_item.key.clone(),
											canonicalize(dep_root).get_or(dep_root)
										)
									}
								}
							}
						}
					}
				}
			}
		} else {
			diags.parse_err(Span(file: manifest_path), "invalid ms.toml")
		}
	}

	return ProjectConfig(
		root: root.clone(), name: name, entry: canonicalize(entry).get_or(entry),
		deps: deps, stdlib_dir: find_stdlib_dir(root)
	)
}

export fn resolve_import(cfg &ProjectConfig, from_file, spec &String) String? {
	if spec.starts_with("@std/") {
		if cfg.stdlib_dir.is_empty() { return null }

		rel := spec.slice(5, spec.length())
		p := lexical_path(cfg.stdlib_dir).join([rel]).text
		return canonicalize(p).get_or(p)
	}

	if spec.starts_with("@") {
		slash := spec.index_of("/")
		if slash == null { return null }

		alias := spec.slice(0, slash)
		rel := spec.slice(slash + 1, spec.length())
		dep_root := cfg.deps.get(alias)
		if dep_root == null { return null }

		p := lexical_path(dep_root.clone()).join(["src", rel]).text
		if exists(p).get_or(false) { return canonicalize(p).get_or(p) }

		p2 := lexical_path(dep_root.clone()).join([rel]).text
		return canonicalize(p2).get_or(p2)
	}

	dir := lexical_path(from_file).dirname().text
	joined := lexical_path(dir).join([spec.clone()]).text
	return canonicalize(joined).get_or(joined)
}

export fn load_program(
	input_path &String, include_std Bool, var diags &DiagBag
) LoadedProgram {
	cfg := load_config(input_path, diags)
	var modules = List[Module]()
	var sources = Map[String, String]()
	var path_to_idx = Map[String, UInt32]()
	var edges = List[List[UInt32]]()
	var queue = List[String]()

	if exists(cfg.entry).get_or(false) {
		path_to_idx.add(cfg.entry.clone(), 0)
		queue.append(cfg.entry.clone())
	} else {
		diags.resolve_err(Span(file: cfg.entry.clone()), f"file not found: {cfg.entry}")
	}

	var qi UInt = 0

	while qi < queue.length() {
		file := queue[qi].clone()
		qi += 1

		src := read_text(file)

		if src == null {
			diags.resolve_err(Span(file: file.clone()), f"cannot read file: {file}")
			modules.append(
				Module(
					path: file, imports: [], decls: [], allow_effects: []
				)
			)
			edges.append([])
			continue
		}

		sources.add(file.clone(), src.clone())

		m := parse(file, src, diags)
		var deps = List[UInt32]()

		for imp in m.imports {
			if not include_std and imp.path.starts_with("@std/") { continue }

			resolved := resolve_import(cfg, file, imp.path)

			if resolved == null {
				diags.resolve_err(
					imp.span.clone(), f"cannot resolve import '{imp.path}'"
				)
				continue
			}

			existing := path_to_idx.get(resolved)

			if existing != null {
				deps.append(existing)
			} else {
				idx := queue.length().to_uint32() or 0
				path_to_idx.add(resolved.clone(), idx)
				queue.append(resolved)
				deps.append(idx)
			}
		}

		modules.append(m)
		edges.append(deps)
	}

	// Dependency order: imported modules come before importers.
	count := modules.length()
	var rev_edges = List[List[UInt32]](reserve: count)
	for _i in 0..count { rev_edges.append([]) }

	for u in 0..count {
		for dep in edges[u] {
			di := dep.to_uint64()
			if di < count { rev_edges[di].append(u.to_uint32() or 0) }
		}
	}

	order := match topo_sort(count, u => rev_edges[u.to_uint64()].clone()) {
		Order(nodes) => nodes
		Cycle(cyc) => {
			if not cyc.is_empty() {
				first := modules[cyc[0].to_uint64()].path.clone()
				diags.resolve_err(Span(file: first), "cyclic module import detected")
			}

			var fallback = List[UInt32](reserve: count)
			for i in 0..count { fallback.append(i.to_uint32() or 0) }
			fallback
		}
	}

	return LoadedProgram(
		config: cfg, modules: modules, sources: sources, order: order, entry_idx: 0
	)
}
