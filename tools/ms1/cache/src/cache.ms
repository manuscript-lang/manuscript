// ms: allow_effect std.clock.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read

// Lock-free content-addressed `.o` and `.msmod` build cache at
// `<root>/<compiler_id_16>/{obj,mod}/<xx>/<key32>.{o,msmod}`. Mirrors `src/base/cache.{h,c}`:
// atomic temp+rename writes (no fsync, symlink-safe), MS_CACHE=off|on|verify,
// MS_CACHE_MAX_MB (512 MiB default), generation pruning (keeps latest 2 by mtime), and
// combined LRU byte pruning down to 80%.
import (
	Bytes from "@std/bytes.ms",
	env_vars from "@std/os/env.ms",
	create_directory,
	list,
	read_file,
	remove,
	rename,
	set_times,
	stat,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	process_info from "@std/os/process.ms",
	Timestamp, now from "@std/time.ms",

	CACHE_ID_LEN, CACHE_KEY_LEN from "./binary_id.ms",
)

export CACHE_DEFAULT_MAX_MB Int := 512
CACHE_MAX_MB_CAP Int := 1000000
CACHE_KEEP_GENERATIONS Int := 2

export enum CacheMode {
	Off
	On
	Verify
}

export type Cache {
	root, compiler_id, gen_dir, obj_dir, mod_dir String
	mode CacheMode
	max_bytes Int
	writable Bool
	pid, seq Int = 0
	link_dir String = ""
}

// Parses `MS_CACHE` (`off`/`0`/`false`/`no`, `verify`, or default `on`).
export fn cache_mode_from_env() CacheMode {
	env := env_vars().get_or(Map[String, String]())
	raw := (env.get("MS_CACHE") or "").trim().lower()
	if raw == "off" or raw == "0" or raw == "false" or raw == "no" {
		return CacheMode.Off
	}
	if raw == "verify" { return CacheMode.Verify }

	return CacheMode.On
}

// Parses `MS_CACHE_MAX_MB` in megabytes (default 512 MiB; clamped to 1,000,000 MiB).
export fn cache_max_bytes_from_env() Int {
	env := env_vars().get_or(Map[String, String]())
	raw := (env.get("MS_CACHE_MAX_MB") or "").trim()
	if raw.is_empty() { return CACHE_DEFAULT_MAX_MB * 1048576 }

	parsed := raw.parse_int()
	if parsed == null or parsed <= 0 {
		return CACHE_DEFAULT_MAX_MB * 1048576
	}

	clamped := if parsed > CACHE_MAX_MB_CAP { CACHE_MAX_MB_CAP } else { parsed }
	return clamped * 1048576
}

export fn is_hex_name(name &String, expected_len Int) Bool {
	if name.length().to_int_wrapping() != expected_len { return false }

	raw := name.view_bytes()

	for i in 0..raw.length().to_int_wrapping() {
		b := raw.get(i.to_uint64_wrapping()).to_int()
		is_num := b >= 48 and b <= 57
		is_lo := b >= 97 and b <= 102
		if not is_num and not is_lo { return false }
	}

	return true
}

fn mtime_of(path &String) Timestamp {
	info := stat(path, follow_links: false)
	if info.is_error() { return Timestamp(seconds: 0, nanos: 0) }

	return info.get().modified.clone()
}

type GenEntry {
	name, path String
	mtime Timestamp
}

// Keeps the active generation plus the most recent old generation (up to 2 total) by
// mtime.
fn prune_old_generations(root, keep_id &String) Void {
	entries_res := list(root)
	if entries_res.is_error() { return }

	var gens = List[GenEntry]()

	for e in entries_res.get() {
		if e.symlink or not e.directory { continue }
		if e.name == keep_id or not is_hex_name(e.name, CACHE_ID_LEN) { continue }

		full := lexical_path(root.clone()).join([e.name.clone()]).text
		gens.append(
			GenEntry(
				name: e.name.clone(), path: full.clone(), mtime: mtime_of(full)
			)
		)
	}

	max_old := CACHE_KEEP_GENERATIONS - 1
	if gens.length().to_int_wrapping() <= max_old { return }

	// Sort oldest-first so we remove `gens.length() - max_old` oldest generations.
	gens.sort((a, b) => a.mtime.compare(b.mtime))

	drop_count := gens.length().to_int_wrapping() - max_old
	for i in 0..drop_count {
		void remove(gens[i].path, recursive: true)
	}
}

// Opens `<root>/<compiler_id>` (creating `obj/` and `mod/` lazily on store) and
// refreshes the generation mtime.
export fn open_cache(root, compiler_id &String, mode CacheMode, max_bytes Int) Cache {
	if mode == CacheMode.Off or root.is_empty() or compiler_id.is_empty() {
		return Cache(
			root: root.clone(), compiler_id: compiler_id.clone(), gen_dir: "",
			obj_dir: "", mod_dir: "", mode: CacheMode.Off, max_bytes: max_bytes,
			writable: false
		)
	}

	gen_dir := lexical_path(root.clone()).join([compiler_id.clone()]).text
	obj_dir := lexical_path(gen_dir.clone()).join(["obj"]).text
	mod_dir := lexical_path(gen_dir.clone()).join(["mod"]).text
	link_dir := lexical_path(gen_dir.clone()).join(["link"]).text
	var writable = create_directory(gen_dir, recursive: true).is_ok()

	if writable {
		gen_info := stat(gen_dir, follow_links: false)

		if gen_info.is_ok() and gen_info.get().is_directory() {
			ts := now()
			void set_times(gen_dir, ts, ts)
		} else {
			writable = false
		}
	}

	pinfo := process_info()
	pid := if pinfo.is_ok() { pinfo.get().pid } else { 0 }
	return Cache(
		root: root.clone(), compiler_id: compiler_id.clone(), gen_dir: gen_dir,
		obj_dir: obj_dir, mod_dir: mod_dir, mode: mode, max_bytes: max_bytes,
		writable: writable, pid: pid, seq: 0, link_dir: link_dir
	)
}

fn bucket_path(dir, key, ext &String) String {
	if dir.is_empty() or key.length() < 2 { return "" }

	bucket := key.view(0, 2).clone()
	return lexical_path(dir.clone()).join([bucket, f"{key}{ext}"]).text
}

// Computes `<obj_dir>/<key[0..2]>/<key>.o` for a 32-hex key.
export fn cache_object_path(cache &Cache, key &String) String => bucket_path(
	cache.obj_dir, key, ".o"
)

// Computes `<mod_dir>/<key[0..2]>/<key>.msmod` for a 32-hex key.
export fn cache_mod_path(cache &Cache, key &String) String => bucket_path(
	cache.mod_dir, key, ".msmod"
)

// Computes `<link_dir>/<key[0..2]>/<key>.mslink` for a 32-hex key.
export fn cache_link_path(cache &Cache, key &String) String => bucket_path(
	cache.link_dir, key, ".mslink"
)

// Looks up a cached `.o` by 32-hex key; refreshes its mtime on hit and returns its
// path. Empty (0-byte) files and symlinks are treated as misses.
export fn cache_lookup(cache &Cache, key &String) String? {
	if cache.mode != CacheMode.On or not is_hex_name(key, CACHE_KEY_LEN) {
		return null
	}

	path := cache_object_path(cache, key)
	if path.is_empty() { return null }

	info := stat(path, follow_links: false)
	if info.is_error() or not info.get().is_file() or info.get().size <= 0 {
		return null
	}

	ts := now()
	void set_times(path, ts, ts)
	return path
}

fn bucket_read_lookup(cache &Cache, dir, key, ext &String) Bytes? {
	if cache.mode != CacheMode.On or not is_hex_name(key, CACHE_KEY_LEN) {
		return null
	}

	path := bucket_path(dir, key, ext)
	if path.is_empty() { return null }

	info := stat(path, follow_links: false)
	if info.is_error() or not info.get().is_file() or info.get().size <= 0 {
		return null
	}

	if data := read_file(path).wait() {
		if data.is_empty() { return null }

		ts := now()
		void set_times(path, ts, ts)
		return data
	}

	return null
}

// Looks up a cached `.msmod` by 32-hex key; refreshes its mtime on hit and returns
// its bytes. Empty (0-byte) files and symlinks are treated as misses.
export fn cache_mod_lookup(cache &Cache, key &String) Bytes? => bucket_read_lookup(
	cache, cache.mod_dir, key, ".msmod"
)

// Looks up a cached `.mslink` manifest by 32-hex key (only in `CacheMode.On`);
// refreshes its mtime on hit and returns its bytes.
export fn cache_link_lookup(cache &Cache, key &String) Bytes? => bucket_read_lookup(
	cache, cache.link_dir, key, ".mslink"
)

// Refreshes the mtime of an existing `.msmod` entry after a cache hit so combined LRU
// pruning preserves frequently-hit modules alongside `.o` objects.
export fn cache_mod_touch(cache &Cache, key &String) Void {
	if (
		cache.mode != CacheMode.On or not cache.writable
		or not is_hex_name(key, CACHE_KEY_LEN)
	) {
		return
	}

	path := cache_mod_path(cache, key)
	if path.is_empty() { return }

	info := stat(path, follow_links: false)
	if info.is_error() or not info.get().is_file() { return }

	ts := now()
	void set_times(path, ts, ts)
}

fn bucket_store(var cache &Cache, dir, key, ext &String, data &Bytes) String? {
	if (
		cache.mode == CacheMode.Off or not cache.writable or data.is_empty()
		or dir.is_empty() or not is_hex_name(key, CACHE_KEY_LEN)
	) {
		return null
	}

	path := bucket_path(dir, key, ext)
	if path.is_empty() { return null }

	bucket_dir := lexical_path(dir.clone()).join([key.view(0, 2).clone()]).text

	if create_directory(bucket_dir, recursive: true).is_error() {
		cache.writable = false
		return null
	}

	dir_info := stat(dir, follow_links: false)
	bucket_info := stat(bucket_dir, follow_links: false)

	if (
		dir_info.is_error() or not dir_info.get().is_directory()
		or bucket_info.is_error() or not bucket_info.get().is_directory()
	) {
		cache.writable = false
		return null
	}

	cache.seq += 1

	tmp_path := lexical_path(bucket_dir).join(
		[f".tmp.{cache.pid}.{cache.seq}.{key}"]
	).text

	if write_file(tmp_path, data, replace: true).wait().is_error() {
		void remove(tmp_path)
		cache.writable = false
		return null
	}

	if rename(tmp_path, path).is_error() {
		void remove(tmp_path)

		// Another concurrent build may have placed the identical content-addressed
		// entry first.
		existing := stat(path, follow_links: false)
		if (
			existing.is_ok() and existing.get().is_file()
			and existing.get().size == data.length()
		) {
			return path
		}

		return null
	}

	return path
}

// Atomically stores non-empty object bytes under `key` via a sibling temp file and
// `rename` (no per-object fsync, never follows destination symlinks).
export fn cache_store(
	var cache &Cache, key &String, data &Bytes
) String? => bucket_store(cache, cache.obj_dir.clone(), key, ".o", data)

// Atomically stores non-empty `.msmod` bytes under `key`.
export fn cache_mod_store(var cache &Cache, key &String, data &Bytes) Bool => (
	bucket_store(cache, cache.mod_dir.clone(), key, ".msmod", data) != null
)

// Atomically stores non-empty `.mslink` manifest bytes under `key`.
export fn cache_link_store(var cache &Cache, key &String, data &Bytes) Bool => (
	bucket_store(cache, cache.link_dir.clone(), key, ".mslink", data) != null
)

fn bucket_verify_bytes(cache &Cache, dir, key, ext, label &String, fresh &Bytes) Void! {
	if (
		cache.mode != CacheMode.Verify or dir.is_empty()
		or not is_hex_name(key, CACHE_KEY_LEN)
	) {
		return ok(void)
	}

	path := bucket_path(dir, key, ext)
	if path.is_empty() { return ok(void) }

	info := stat(path, follow_links: false)
	if info.is_error() or not info.get().is_file() or info.get().size <= 0 {
		return ok(void)
	}

	cached_res := read_file(path).wait()
	if cached_res.is_error() {
		return error(Error(f"MS_CACHE=verify: cannot read cached {label} {path}"))
	}

	cached := cached_res.get()
	if cached != fresh {
		return error(Error(
			f"MS_CACHE=verify: cached {label} mismatch for key {key} ({path}: cached {cached.length()} bytes, fresh {fresh.length()} bytes)"
		))
	}
}

// In `MS_CACHE=verify` mode, compares freshly compiled bytes against any cached `.o`.
export fn cache_verify_bytes(
	cache &Cache, key &String, fresh &Bytes
) Void! => bucket_verify_bytes(cache, cache.obj_dir, key, ".o", "object", fresh)

// In `MS_CACHE=verify` mode, compares freshly encoded bytes against any cached
// `.msmod`.
export fn cache_mod_verify_bytes(
	cache &Cache, key &String, fresh &Bytes
) Void! => bucket_verify_bytes(cache, cache.mod_dir, key, ".msmod", "module", fresh)

// In `MS_CACHE=verify` mode, compares freshly encoded bytes against any cached
// `.mslink` manifest.
export fn cache_link_verify_bytes(
	cache &Cache, key &String, fresh &Bytes
) Void! => bucket_verify_bytes(
	cache, cache.link_dir, key, ".mslink", "link manifest", fresh
)

type PruneEntry {
	key, path String
	size Int
	mtime Timestamp
}

fn collect_bucket_entries(
	dir, ext &String, pinned &Map[String, Bool], var total &Int,
	var evictable &List[PruneEntry]
) Void {
	if dir.is_empty() { return }

	buckets_res := list(dir)
	if buckets_res.is_error() { return }

	ext_len := ext.length()

	for b in buckets_res.get() {
		if b.symlink or not b.directory { continue }

		bpath := lexical_path(dir.clone()).join([b.name.clone()]).text
		files_res := list(bpath)
		if files_res.is_error() { continue }

		for f in files_res.get() {
			if (
				f.symlink or f.directory or f.name.starts_with(".")
				or not f.name.ends_with(ext) or f.name.length() <= ext_len
			) {
				continue
			}

			fpath := lexical_path(bpath.clone()).join([f.name.clone()]).text
			info := stat(fpath, follow_links: false)
			if info.is_error() or not info.get().is_file() { continue }

			sz := info.get().size
			if sz > 0 { total += sz.to_int_wrapping() }

			key := f.name.view(0, f.name.length() - ext_len).clone()
			if pinned.get(key) == true { continue }

			evictable.append(PruneEntry(
				key: key, path: fpath, size: sz.to_int_wrapping(),
				mtime: info.get().modified.clone()
			))
		}
	}
}

// Prunes old generations (keeping latest 2) and evicts oldest unpinned `.o`, `.msmod`,
// and `.mslink` entries down to 80% of `cache.max_bytes`.
export fn cache_prune(cache &Cache, keep_keys &List[String]) Void {
	if (
		cache.mode == CacheMode.Off or not cache.writable or cache.max_bytes <= 0
		or cache.gen_dir.is_empty()
	) {
		return
	}

	prune_old_generations(cache.root, cache.compiler_id)

	var pinned = Map[String, Bool]()
	for k in keep_keys {
		pinned[k.clone()] = true
	}

	var total = 0
	var evictable = List[PruneEntry]()
	collect_bucket_entries(cache.obj_dir, ".o", pinned, total, evictable)
	collect_bucket_entries(cache.mod_dir, ".msmod", pinned, total, evictable)
	collect_bucket_entries(cache.link_dir, ".mslink", pinned, total, evictable)
	if total <= cache.max_bytes { return }

	target := (cache.max_bytes / 5) * 4
	evictable.sort((a, b) => a.mtime.compare(b.mtime))

	for entry in evictable {
		if total <= target { break }

		if remove(entry.path).is_ok() {
			if total >= entry.size {
				total -= entry.size
			} else {
				total = 0
			}
		}
	}
}
