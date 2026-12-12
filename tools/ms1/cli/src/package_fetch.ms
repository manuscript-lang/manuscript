// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.random.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// The git-backed remote of the resolver: listing tags, downloading into a temporary
// directory, hashing, and storing the verified package in the cache
// (src/cli/package_fetch.c).
import (
	uuid_v4 from "@std/data/uuid.ms",
	create_directory,
	exists,
	read_file,
	remove,
	rename,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",

	protect, unprotect from "./package_cache.ms",
	git_run from "./package_git.ms",
	reject_unportable, validate_package from "./package_validate.ms",
	LockEntry,
	cache_dir,
	hash_index,
	index_path,
	index_tree,
	is_hex from "@project/lock.ms",
	read_manifest from "@project/package_manifest.ms",
	Fetched, Remote from "@project/solve.ms",
)

fn protocols_for(url &String, nested Bool) String {
	if nested or url.starts_with("https://") { return "https" }
	return "https:file"
}

fn tag_of(line &String) String? {
	cut := line.split_once("\trefs/tags/")
	if cut == null { return null }

	return cut.after.clone()
}

// The tag names of the repository at `url`.
fn git_tags(url &String) List[String]! {
	listing := git_run(
		null, protocols_for(url, false),
		["ls-remote", "--tags", "--refs", "--", url.clone()]
	)?
	var tags = List[String]()

	for line in listing.split("\n") {
		tag := tag_of(line)
		if tag != null { tags.append(tag.clone()) }
	}

	return ok(tags)
}

// Whether the cache holds the package with `hash` exactly as it was stored: its index
// is the one the hash names and its files are the ones the index lists.
fn cached_intact(cache, hash &String) Bool {
	stored := read_file(index_path(cache.clone(), hash.clone())).wait()
	if stored.is_error() { return false }

	index := stored.get().decode_utf8() or ""
	if hash_index(index) != hash { return false }

	found := index_tree(lexical_path(cache.clone()).join([hash.clone()]).text)
	return found.is_ok() and found.get() == index
}

// Stores the checked package in `temporary` as `<cache>/<hash>`. The index goes first
// and atomically, so a directory that exists is complete beside its index.
fn store(cache, hash, index, temporary &String) Void! {
	if cached_intact(cache, hash) { return ok(void) }

	index_file := index_path(cache.clone(), hash.clone())
	staged := f"{index_file}.staged"
	destination := lexical_path(cache.clone()).join([hash.clone()]).text
	written := write_file(staged.clone(), index.clone(), true).wait()
	if written.is_error() or rename(staged, index_file.clone()).is_error() {
		return error(Error(
			f"cannot write {index_file}; check that the cache directory is writable"
		))
	}

	if exists_at(destination) {
		unprotect(destination)
		void remove(destination.clone(), true)
	}

	moved := rename(temporary.clone(), destination.clone())
	if moved.is_error() and not cached_intact(cache, hash) {
		return error(
			Error(
				f"store {destination}: cannot move the package into the cache"
			)
		)
	}

	protect(destination)
}

fn exists_at(path &String) Bool => exists(path.clone()).get_or(false)

// One package being downloaded.
type Download {
	url, reference, temporary, cache, protocols String
	// The commit and hash the lock file pins, empty for the newest state of the
	// reference.
	pinned_revision, pinned_hash String
}

fn Download.git(args &List[String]) String! {
	return git_run(self.temporary.clone(), self.protocols.clone(), args)
}

fn Download.git_quiet(args &List[String]) Void! {
	void self.git(args)?
}

fn Download.is_commit() Bool => (
	not self.pinned_revision.is_empty() or is_hex(self.reference, 40)
)

fn Download.fetch_revision() Void! {
	revision := if self.pinned_revision.is_empty() { self.reference.clone() } else { self.pinned_revision.clone() }
	refspec := f"refs/tags/{self.reference}:refs/tags/{self.reference}"
	target := if self.is_commit() { revision } else { refspec }
	fetched := self.git_quiet(
		["fetch", "--quiet", "--depth", "1", "--", "origin", target]
	)
	if fetched.is_ok() { return }

	said := fetched.err().message.clone()
	if not self.is_commit() and said.contains("couldn't find remote ref") {
		return error(Error(
			f"package {self.url}: {self.reference} is not a tag of {self.url}: {said}"
		))
	}

	return error(Error(f"package {self.url}: {said}"))
}

// The commit the checkout is at: the first 40-digit line git printed.
fn Download.resolve_commit() String! {
	name := if self.is_commit() { "FETCH_HEAD" } else { f"refs/tags/{self.reference}^\{commit\}" }
	output := self.git(["rev-parse", "--verify", name])?
	found := output.split("\n").find(line => is_hex(line, 40))
	if found == null { return error(Error("git rev-parse printed no commit")) }

	return ok(found.clone())
}

// Downloads, checks and stores the package, and returns the lock entry that pins it.
fn Download.run() LockEntry! {
	self.git_quiet(["init", "--quiet"])?
	self.git_quiet(["remote", "add", "--", "origin", self.url.clone()])?
	self.fetch_revision()?

	commit := self.resolve_commit()?
	self.git_quiet(["checkout", "--quiet", "--force", commit.clone(), "--"])?
	reject_unportable(self.url, self.temporary, self.protocols)?
	void remove(lexical_path(self.temporary.clone()).join([".git"]).text, true)

	index := index_tree(self.temporary.clone()).map_error(
		cause => Error(f"package {self.url}: {cause.message}")
	)?
	hash := hash_index(index)
	if not self.pinned_hash.is_empty() and self.pinned_hash != hash {
		return error(Error(
			f"package {self.url} at {self.pinned_revision} no longer matches ms.lock (locked {self.pinned_hash}, got {hash}); the source changed, so review it and run `ms install --update {self.url}` if you trust it"
		))
	}

	validate_package(self.url, self.temporary)?
	store(self.cache, hash, index, self.temporary)?
	return ok(LockEntry("", "", commit, hash))
}

// Downloads into a fresh directory under the cache, which is removed afterwards.
fn download(url, reference &String, locked &LockEntry?, nested Bool) LockEntry! {
	cache := cache_dir()
	create_directory(cache.clone(), true).map_error(
		cause => Error(
			f"cannot create the cache directory {cache}; check that its parent is writable"
		)
	)?

	temporary := lexical_path(cache.clone()).join([f".tmp-{uuid_v4()?}"]).text
	create_directory(temporary.clone()).map_error(
		cause => Error(f"create {cache}: cannot make a temporary directory")
	)?

	pinned := locked.clone() or LockEntry("", "", "", "")
	pending := Download(
		url.clone(), reference.clone(), temporary.clone(), cache.clone(),
		protocols_for(url, nested), pinned.revision.clone(), pinned.sha256.clone()
	)
	entry := pending.run()
	void remove(temporary, true)
	return entry
}

fn git_fetch(url, reference &String, locked &LockEntry?, nested Bool) Fetched! {
	cache := cache_dir()
	var entry = LockEntry("", "", "", "")

	if locked != null and cached_intact(cache, locked.sha256) {
		entry = locked.clone()
	} else {
		entry = download(url, reference, locked, nested)?
	}

	entry.spec = f"{url}#{reference}"

	manifest_path := lexical_path(cache.clone()).join(
		[entry.sha256.clone(), "ms.toml"]
	).text
	manifest := read_manifest(manifest_path).map_error(
		cause => Error(f"package {url}: {cause.message}")
	)?
	return ok(Fetched(entry, manifest))
}

// The remote the resolver reads: tags from `git ls-remote`, packages from `git fetch`.
export fn git_remote() Remote => Remote(git_tags, git_fetch)
