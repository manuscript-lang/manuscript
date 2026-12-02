// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// Attaches the packages a project reaches: reads ms.lock, loads each locked copy from
// the package cache, checks it against its index, and wires its own dependencies, so an
// import written in any package finds the source directory of what it names
// (src/compiler/project/attach.c).
import (
	Bytes from "@std/bytes.ms",
	sha256 from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",
	canonicalize, exists, read_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",

	LockEntry,
	cache_dir,
	copy_id,
	entry_version,
	hash_index,
	index_path,
	read_lock,
	repo_key from "./lock.ms",
	Dependency, PackageManifest, SourceKind, read_manifest from "./package_manifest.ms",
	bucket_equal,
	requirement_bucket,
	requirement_matches,
	version_bucket from "./semver.ms",
	check_version, describe_dependency from "./solve.ms",
	Workspace, find_workspace, member_at, member_manifest from "./workspace.ms",
)

// The most nested packages one project may pull in a chain.
MAX_DEPTH := 8

// A package a project reaches: a fetched copy checked against the lock, or a workspace
// member.
export type Package {
	// `github.com/acme/wire@v1.4.2`, or `workspace/<member>`, what diagnostics call the
	// copy after an `@`, and the lock's `url#tag` or `workspace member <name>`.
	id, key, spec String
	// The canonical directory holding the package files.
	root String
	manifest PackageManifest
	// Expected SHA-256 of each file, by `/` path below the root; empty for a member,
	// whose files are the project's own.
	files Map[String, String]
	member Bool
}

// What attaching produced.
export type Attached {
	// For the project and every package, by its manifest file: the root directory of
	// each package it reaches, by dependency name.
	scopes Map[String, Map[String, String]]
	packages List[Package]
}

type Wiring {
	lock List[LockEntry]
	cache String
	loaded List[Package]
	// The copies and members on the path from the project, to catch cycles.
	chain List[String]
	scopes Map[String, Map[String, String]]
	workspace Workspace?
}

fn loaded_id(wiring Wiring, id String) Package? {
	for package in wiring.loaded {
		if package.id == id { return package.clone() }
	}
	return null
}

// ---- the index ----

// The file hashes of a package from its index, checked against the lock's hash.
fn read_files(cache, hash, id String) Map[String, String]! {
	path := index_path(cache, hash)
	raw := read_file(path.clone()).wait().map_error(
		cause => Error(f"open {path}: {cause.message}")
	)?
	text := raw.into_string() or ""
	if hash_index(text) != hash {
		return error(
			Error(
				f"the index of package {id} does not match ms.lock; run `ms install` to restore it"
			)
		)
	}

	var files = Map[String, String]()

	for line in text.split("\n") {
		zero := line.index_of("\u{0}")
		if zero == null { continue }

		files.add(line.slice(0, zero), line.slice(zero + 1, line.length()))
	}

	return ok(files)
}

// Whether `bytes` is the content the lock holds for `relative` in `package`.
export fn verify_file(package Package, relative String, bytes Bytes) Void! {
	if package.member { return ok(void) }

	expected := package.files.get(relative)
	if expected == null {
		return error(
			Error(
				f"{package.key}/{relative} is not in the locked package; run `ms install` to restore it"
			)
		)
	}
	if hex_encode(sha256(bytes)) != expected {
		return error(
			Error(
				f"{package.key}/{relative} in the cache does not match ms.lock; run `ms install` to restore it"
			)
		)
	}
}

// ---- the lock entry a dependency names ----

fn locked_for(wiring Wiring, dependency Dependency) LockEntry? {
	if dependency.kind != SourceKind.Version {
		id := copy_id(dependency.url, dependency.reference)
		for entry in wiring.lock {
			if entry.id == id { return entry.clone() }
		}
		return null
	}

	requirement := dependency.requirement
	if requirement == null { return null }

	prefix := f"{repo_key(dependency.url)}@"
	bucket := requirement_bucket(requirement.clone())

	for entry in wiring.lock {
		version := entry_version(entry.clone())
		if version == null or not entry.id.starts_with(prefix) { continue }
		if (
			bucket_equal(version_bucket(version.clone()), bucket)
			and requirement_matches(requirement.clone(), version.clone())
		) {
			return entry.clone()
		}
	}

	return null
}

fn locked_error(dependency Dependency) Error {
	return Error(
		f"ms.lock has no copy of {repo_key(dependency.url)} for {dependency.name} = {describe_dependency(dependency.clone())}; run `ms install` to resolve and pin it"
	)
}

// ---- effects ----

// Whether the effect pattern `declared` is inside what the pattern `allowed` permits.
fn pattern_covers(allowed, declared String) Bool {
	if allowed == "*" or allowed == declared { return true }

	if allowed.ends_with(".*") {
		prefix := allowed.slice(0, allowed.length() - 2)
		return declared == prefix or declared.starts_with(f"{prefix}.")
	}

	if allowed.starts_with("*.") {
		return (
			not declared.contains("*")
			and declared.ends_with(allowed.slice(1, allowed.length()))
		)
	}

	return false
}

// An effect of `declared` that no pattern of `allowed` covers.
fn uncovered(allowed, declared List[String]) String? {
	for effect in declared {
		if not allowed.any(
			pattern => pattern_covers(pattern, effect)
		) { return effect.clone() }
	}
	return null
}

fn quoted_list(items List[String]) String {
	return f"[{items.map(item => f"\"{item}\"").join(", ")}]"
}

// What a project allows one package: the effects it declares must be covered by the
// asker's `[effects]` entry for the alias, and by the asker's own effects.
fn check_effects(
	scope PackageManifest,
	alias,
	id,
	asker String,
	package PackageManifest,
) Void! {
	label := if id.starts_with("workspace/") {
		f"workspace member {id.slice(10, id.length())}"
	} else {
		f"package {id}"
	}
	var allowed = List[String]()
	for entry in scope.allowed_effects {
		if entry.name == alias { allowed = entry.patterns.clone() }
	}

	missing := uncovered(allowed, package.effects)

	if missing != null {
		if asker.is_empty() {
			return error(
				Error(
					f"{label} may use {missing}, which this project does not allow; add `{alias} = [\"{missing}\"]` under [effects] in ms.toml if you trust it"
				)
			)
		}
		return error(
			Error(
				f"{label} may use {missing}, which {asker} does not allow for {alias}; {asker} would have to allow it under [effects], so ask its author, or require a version of {alias} that does not use {missing}"
			)
		)
	}

	if asker.is_empty() { return ok(void) }

	beyond := uncovered(scope.effects, package.effects)
	if beyond != null {
		return error(
			Error(
				f"{label} may use {beyond}, but {asker} declares only {quoted_list(scope.effects)}; a package cannot hand a dependency effects it does not have itself"
			)
		)
	}
}

// ---- loading ----

// The checks on a locked copy's manifest that need no wiring.
fn check_copy(id String, entry LockEntry, package PackageManifest) Void! {
	if not package.embeds.is_empty() {
		return error(
			Error(
				f"package {id} declares [embed]; a package holds source only"
			)
		)
	}

	hash := entry.spec.index_of("#")
	if hash != null {
		check_version(
			"package",
			entry.spec.slice(0, hash),
			entry.spec.slice(hash + 1, entry.spec.length()),
			package,
		)?
	}
	if not package.path_dependencies.is_empty() or package.is_workspace {
		return error(
			Error(
				f"package {id} uses a path dependency or [workspace]; a fetched package depends on urls only"
			)
		)
	}
}

fn read_package(id, manifest_file String) PackageManifest! {
	return read_manifest(manifest_file).map_error(
		cause => Error(f"package {id}: {cause.message}")
	)
}

// Reads and checks one locked copy, and wires its own dependencies.
fn load_copy(var wiring Wiring, id String, entry LockEntry) Package! {
	directory := join([wiring.cache.clone(), entry.sha256.clone()])
	if not exists(directory.clone()).get_or(false) {
		return error(
			Error(
				f"package {id} ({entry.spec}) is not in the cache {directory}; run `ms install` to download it"
			)
		)
	}

	files := read_files(wiring.cache, entry.sha256, id)?
	root := canonicalize(directory.clone()).map_error(
		cause => Error(f"lstat {directory}: {cause.message}")
	)?
	manifest_file := join([root.clone(), "ms.toml"])
	raw := read_file(manifest_file.clone()).wait().map_error(
		cause => Error(f"open {manifest_file}: {cause.message}")
	)?
	var package = Package(
		id.clone(),
		f"@{id}",
		entry.spec.clone(),
		root.clone(),
		PackageManifest(root.clone(), manifest_file.clone()),
		files,
		false,
	)
	verify_file(package, "ms.toml", raw)?
	package.manifest = read_package(id, manifest_file)?
	check_copy(id, entry, package.manifest)?
	wiring.chain.append(id.clone())

	wired := wire(wiring, package.manifest, id)
	wiring.chain.remove(wiring.chain.length() - 1)
	if wired.is_error() { return error(wired.err().clone()) }

	return ok(package)
}

// Loads the workspace member at `directory` once and returns its id.
fn load_member(var wiring Wiring, alias, directory String) String! {
	workspace := wiring.workspace
	if workspace == null {
		return error(
			Error(
				f"{alias} is a path dependency, but no ancestor ms.toml has [workspace] members listing this project; add a workspace root or use a url dependency"
			)
		)
	}

	member := member_at(workspace.clone(), directory)
	if member == null {
		return error(
			Error(
				f"{alias} points at {directory}, which is not a workspace member; list it under [workspace] members in {workspace.root}/ms.toml"
			)
		)
	}

	id := f"workspace/{member.name}"
	if wiring.chain.contains(id) {
		return error(
			Error(
				f"workspace member {member.name} depends on itself through {alias}; members cannot form a cycle"
			)
		)
	}
	if loaded_id(wiring, id) != null { return ok(id) }

	manifest := read_package(id, member_manifest(member.clone()))?
	package := Package(
		id.clone(),
		f"@{id}",
		f"workspace member {member.name}",
		member.root.clone(),
		manifest.clone(),
		Map[String, String](),
		true,
	)
	wiring.chain.append(id.clone())

	wired := wire(wiring, manifest, id)
	wiring.chain.remove(wiring.chain.length() - 1)
	if wired.is_error() { return error(wired.err().clone()) }

	wiring.loaded.append(package)
	return ok(id)
}

fn wire_url(
	var wiring Wiring,
	var deps Map[String, String],
	scope PackageManifest,
	dependency Dependency,
	asker String,
) Void! {
	entry := locked_for(wiring, dependency)
	if entry == null { return error(locked_error(dependency)) }
	if wiring.chain.contains(entry.id) {
		return error(Error(f"package {entry.id} depends on itself"))
	}

	if loaded_id(wiring, entry.id) == null {
		copy := load_copy(wiring, entry.id, entry.clone())?
		wiring.loaded.append(copy)
	}

	package := loaded_id(wiring, entry.id)
	if package == null { return ok(void) }

	check_effects(scope, dependency.name, entry.id, asker, package.manifest)?
	deps.add(dependency.name.clone(), package.manifest.root.clone())
}

// Wires every dependency of `scope`: its source directories land in the scope's entry
// of
// `wiring.scopes`.
fn wire(var wiring Wiring, scope PackageManifest, asker String) Void! {
	if wiring.chain.length() >= MAX_DEPTH {
		return error(Error(f"packages nest more than {MAX_DEPTH} deep at {asker}"))
	}

	var deps = Map[String, String]()
	for dependency in scope.dependencies {
		wire_url(wiring, deps, scope, dependency, asker)?
	}

	for entry in scope.path_dependencies.entries() {
		id := load_member(wiring, entry.key, entry.value)?
		package := loaded_id(wiring, id)
		if package == null { continue }

		check_effects(scope, entry.key, id, asker, package.manifest)?
		deps.add(entry.key.clone(), package.manifest.root.clone())
	}

	wiring.scopes.add(scope.file.clone(), deps)
}

// Package files are named `@name/...`; a project path with that spelling would be
// mistaken for package code.
fn check_alias_collisions(project PackageManifest) Void! {
	var names = project.dependencies.map(dependency => dependency.name.clone())
	names.extend(project.path_dependencies.keys())
	for name in names {
		if exists(join([project.root.clone(), name.clone()])).get_or(false) {
			return error(
				Error(
					f"the project has a file or directory named {name}, which is also a dependency name; rename it, names starting with @ are reserved for packages"
				)
			)
		}
	}
}

// The directory holding the lock: a workspace's root, else the project's.
fn root_of(workspace Workspace?, project PackageManifest) String {
	if workspace == null { return project.root.clone() }
	return workspace.root.clone()
}

// Attaches the packages `project` reaches. A project with no dependencies reaches none.
export fn attach_packages(project PackageManifest) Attached! {
	if project.dependencies.is_empty() and project.path_dependencies.is_empty() {
		return ok(Attached(Map[String, Map[String, String]](), []))
	}

	workspace := find_workspace(project.file)?
	check_alias_collisions(project)?

	// A workspace shares the lock at its root.
	lock_root := root_of(workspace, project)
	var wiring = Wiring(
		read_lock(lock_root)?,
		cache_dir(),
		[],
		[],
		Map[String, Map[String, String]](),
		workspace,
	)
	wire(wiring, project, "")?
	return ok(
		Attached(
			wiring.scopes,
			wiring.loaded.sorted((a, b) => a.id.compare(b.id)),
		)
	)
}
