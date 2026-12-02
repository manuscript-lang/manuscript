// Dependency resolution the way Cargo does it: one copy of a repository per compatible
// range.
//
// The resolver reads requirements from the roots and from every package it has picked,
// picks the highest tag that satisfies all requirements in a bucket, and repeats until
// the picks stop changing, because a package that is picked no longer asks for what the
// package it replaced asked for. All network and disk work goes through the `tags` and
// `fetch` functions of `Remote`.
import (
	Version from "@std/data/semver.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	LockEntry, copy_id, entry_version, id_of_spec, is_hex, repo_key from "./lock.ms",
	Dependency, PackageManifest, SourceKind from "./package_manifest.ms",
	Bucket,
	bucket_equal,
	parse_requirement,
	requirement_bucket,
	requirement_matches,
	requirement_text,
	version_bucket,
	version_of_tag from "./semver.ms",
)

// A downloaded package: the lock entry that pins it and its manifest.
export type Fetched {
	entry LockEntry
	manifest PackageManifest
}

// What the resolver needs from the network and the cache.
export type Remote {
	// The tag names of the repository at `url`.
	tags fn(String) List[String]!
	// Downloads `url` at `reference` (a tag or a 40-digit commit) and reads its
	// manifest. With a lock entry, fetches exactly that revision and checks its hash.
	// The flag limits the transport to `https`.
	fetch fn(String, String, LockEntry?, Bool) Fetched!
}

// A manifest and the name diagnostics call its asker: `the project` or a workspace
// member.
export type Root {
	name String
	manifest PackageManifest
}

// One picked copy of a repository.
export type Copy {
	id, url, reference String
	entry LockEntry
	manifest PackageManifest
}

export type RootName {
	alias String
	// The copy the name reaches.
	id String
}

export type Resolved {
	// Sorted by id.
	copies List[Copy] = []
	// Sorted by alias.
	roots List[RootName] = []
}

export type ResolveRequest {
	roots List[Root]
	// The existing lock, sorted by id; its picks are kept while they satisfy every
	// requirement.
	old List[LockEntry]
	// Names whose repositories are picked again.
	update List[String]
}

// A requirement some manifest makes of a repository.
type Ask {
	// `the project` or a copy's id.
	asker, alias String
	dep Dependency
	repo String
	nested Bool
}

// A copy to build: the repository and bucket (or pin) it stands for.
type Group {
	repo String
	has_bucket Bool
	bucket Bucket
}

type Choice {
	group Group
	url, reference String
}

type Download {
	url, reference String
	fetched Fetched
}

type VersionTag {
	version Version
	tag String
}

type TagSet {
	repo String
	tags List[VersionTag]
}

// The most rounds before the resolver gives up on a graph whose picks keep changing.
MAX_ROUNDS := 64

type Solver {
	request ResolveRequest
	remote Remote
	asks List[Ask] = []
	chosen List[Choice] = []
	downloads List[Download] = []
	tag_sets List[TagSet] = []
}

fn group_equal(a, b Group) Bool {
	return (
		a.repo == b.repo
		and a.has_bucket == b.has_bucket
		and (not a.has_bucket or bucket_equal(a.bucket, b.bucket))
	)
}

fn number_order(a, b Int) Int => if a < b { -1 } else if a > b { 1 } else { 0 }

fn choice_id(choice Choice) String => copy_id(choice.url, choice.reference)

// The source as a person would write it: `v1.0.0`, a commit, or `^1.2`.
export fn describe_dependency(dependency Dependency) String {
	if dependency.kind != SourceKind.Version { return dependency.reference.clone() }

	requirement := dependency.requirement
	if requirement == null { return "" }

	return requirement_text(requirement.clone())
}

fn version_text(version Version) String => version.to_string()

// A requirement that names the release before `v`, as a hint in an error.
fn earlier(v Version) String {
	if v.patch > 0 { return f"{v.major}.{v.minor}.{v.patch - 1}" }
	if v.minor > 0 { return f"{v.major}.{v.minor - 1}" }

	return f"{if v.major > 0 { v.major - 1 } else { 0 }}"
}

// A tagged release whose manifest names another version is a mistake in the repository
// that blocks every user of it, so the error says how to get past it. `what` is
// `package` or `dependency`.
export fn check_version(what, url, reference String, manifest PackageManifest) Void! {
	tagged := version_of_tag(reference)
	declared := manifest.version
	if tagged == null or declared == null or tagged.compare(
		declared
	) == 0 { return ok(void) }

	return error(
		Error(
			f"{what} tag {reference} of {url} holds ms.toml version {version_text(declared.clone())}, not {version_text(tagged.clone())}; ask the author to fix the tag, or require an earlier version such as ={earlier(tagged.clone())}"
		)
	)
}

fn add_asks(
	var asks List[Ask],
	asker String,
	manifest PackageManifest,
	nested Bool,
) Void {
	for dep in manifest.dependencies {
		asks.append(
			Ask(
				asker.clone(),
				dep.name.clone(),
				dep.clone(),
				repo_key(dep.url),
				nested,
			)
		)
	}
}

fn find_download(downloads List[Download], url, reference String) Download? {
	for entry in downloads {
		if entry.url == url and entry.reference == reference { return entry.clone() }
	}
	return null
}

// Every requirement of the roots and of the copies picked so far. A copy counts once,
// however many ask for it.
fn var Solver.collect() Void {
	var asks = List[Ask]()
	for root in self.request.roots {
		add_asks(asks, root.name, root.manifest, false)
	}

	for i in 0..self.chosen.length() {
		choice := self.chosen[i]
		var seen = false
		for j in 0..i {
			if (
				self.chosen[j].url == choice.url
				and self.chosen[j].reference == choice.reference
			) {
				seen = true
			}
		}
		if seen { continue }

		download := find_download(self.downloads, choice.url, choice.reference)
		if download != null {
			add_asks(asks, choice_id(choice.clone()), download.fetched.manifest, true)
		}
	}

	self.asks = asks.sorted(
		(a, b) => if a.asker != b.asker {
			a.asker.compare(b.asker)
		} else {
			a.alias.compare(b.alias)
		}
	)
}

fn choices_equal(a, b List[Choice]) Bool {
	if a.length() != b.length() { return false }

	for i in 0..a.length() {
		if (
			not group_equal(a[i].group.clone(), b[i].group.clone())
			or a[i].url != b[i].url
			or a[i].reference != b[i].reference
		) { return false }
	}
	return true
}

fn satisfies(dep Dependency, version Version) Bool {
	requirement := dep.requirement
	if dep.kind != SourceKind.Version or requirement == null { return false }

	return requirement_matches(requirement.clone(), version.clone())
}

fn tag_satisfies(members List[Ask], tag String) Bool {
	version := version_of_tag(tag)
	if version == null { return false }

	for member in members {
		if not satisfies(member.dep.clone(), version.clone()) { return false }
	}
	return true
}

fn var Solver.tags_of(url String) TagSet! {
	repo := repo_key(url)
	for set in self.tag_sets {
		if set.repo == repo { return ok(set.clone()) }
	}

	names := (self.remote.tags)(url.clone())?
	var found = List[VersionTag]()

	for name in names {
		version := version_of_tag(name)
		if version == null { continue }

		for known in found {
			if known.version.compare(version.clone()) == 0 {
				return error(
					Error(
						f"{url} has both {known.tag} and {name} for version {version_text(version.clone())}; delete one of the tags"
					)
				)
			}
		}
		found.append(VersionTag(version.clone(), name.clone()))
	}

	set := TagSet(
		repo,
		found.sorted(
			(a, b) => if a.version.compare(b.version.clone()) != 0 {
				a.version.compare(b.version.clone())
			} else {
				a.tag.compare(b.tag)
			}
		),
	)
	self.tag_sets.append(set.clone())
	return ok(set)
}

fn fail_no_tag(repo String, members List[Ask], listed TagSet, bucket Bucket) Error {
	var asked = List[String]()
	var by_one = false

	for ask in members {
		asked.append(f"{ask.asker} asks {describe_dependency(ask.dep.clone())}")

		for entry in listed.tags {
			own := version_bucket(entry.version.clone())
			if (
				bucket_equal(own.clone(), bucket.clone())
				and satisfies(ask.dep.clone(), entry.version.clone())
			) {
				by_one = true
			}
		}
	}

	available := listed.tags.map(entry => version_text(entry.version.clone()))
	asked_text := asked.join(" and ")
	if members.length() > 1 and by_one {
		return Error(
			f"{repo}: {asked_text}; no tag satisfies all of them (tags: {available.join(", ")})"
		)
	}

	names := if available.is_empty() {
		"none"
	} else {
		available.join(", ")
	}
	return Error(f"no tag of {repo} satisfies {asked_text} (tags: {names})")
}

// The highest tag in `bucket` that satisfies every requirement.
fn best(repo String, bucket Bucket, members List[Ask], listed TagSet) String! {
	var i = listed.tags.length()

	while i > 0 {
		entry := listed.tags[i - 1]
		i -= 1
		if not bucket_equal(version_bucket(entry.version.clone()), bucket.clone()) { continue }

		var all = true
		for member in members {
			if not satisfies(member.dep.clone(), entry.version.clone()) { all = false }
		}
		if all { return ok(entry.tag.clone()) }
	}

	return error(fail_no_tag(repo, members, listed, bucket))
}

fn locked_for(old List[LockEntry], url, reference String) LockEntry? {
	spec := f"{url}#{reference}"
	for entry in old {
		if entry.spec == spec { return entry.clone() }
	}
	return null
}

fn var Solver.download(url, reference String, locked LockEntry?, nested Bool) Void! {
	fetched := (self.remote.fetch)(url.clone(), reference.clone(), locked, nested)?
	check_version("package", url, reference, fetched.manifest)?
	self.downloads.append(Download(url.clone(), reference.clone(), fetched))
}

fn var Solver.nested_ask_of(repo String) Bool {
	for ask in self.asks {
		if ask.nested and repo_key(ask.dep.url) == repo { return true }
	}
	return false
}

// Every choice is downloaded, and its manifest agrees with its tag.
fn var Solver.download_choices(next List[Choice]) Void! {
	for choice in next {
		if find_download(self.downloads, choice.url, choice.reference) != null { continue }

		locked := locked_for(self.request.old, choice.url, choice.reference)
		nested := self.nested_ask_of(repo_key(choice.url))
		self.download(choice.url, choice.reference, locked, nested)?
	}
}

fn better_name(current, candidate String) Bool {
	// Rust compares (is_commit(current), candidate) > (is_commit(candidate), current).
	a := is_hex(current, 40)
	b := is_hex(candidate, 40)
	if a != b { return a }

	return candidate > current
}

fn var Solver.locked_pin(ask Ask) LockEntry? {
	if self.request.update.contains(ask.alias) { return null }
	return locked_for(self.request.old, ask.dep.url, ask.dep.reference)
}

fn pin_conflict(repo String, first, ask Ask) Error {
	return Error(
		f"{repo} is pinned to {describe_dependency(first.dep.clone())} by {first.asker} and to {describe_dependency(ask.dep.clone())} by {ask.asker}, which are different commits; pin one"
	)
}

// One copy for all pins of a repository, which must name one commit.
fn var Solver.pick_pin(repo String, pins List[Ask]) Choice! {
	var by = pins[0].clone()
	var commit = ""
	var out = Choice(Group(repo.clone(), false, Bucket(0, 0)), "", "")
	var first = true

	for ask in pins {
		reference := ask.dep.reference.clone()
		if find_download(self.downloads, ask.dep.url, reference) == null {
			self.download(
				ask.dep.url,
				reference,
				self.locked_pin(ask.clone()),
				ask.nested,
			)?
		}

		downloaded := find_download(self.downloads, ask.dep.url, reference)
		if downloaded == null { return error(Error(f"{ask.dep.url} was not downloaded")) }

		found := downloaded.fetched.entry.revision.clone()

		if first {
			out = Choice(
				Group(repo.clone(), false, Bucket(0, 0)),
				ask.dep.url.clone(),
				reference,
			)
			by = ask.clone()
			commit = found
			first = false
			continue
		}

		if commit != found { return error(pin_conflict(repo, by.clone(), ask.clone())) }

		if better_name(out.reference, reference) {
			out = Choice(
				Group(repo.clone(), false, Bucket(0, 0)),
				ask.dep.url.clone(),
				reference,
			)
			by = ask.clone()
		}
	}

	return ok(out)
}

fn check_nested_https(list List[Ask]) Void! {
	for ask in list {
		if ask.nested and not ask.dep.url.starts_with("https://") {
			return error(
				Error(
					f"{ask.asker} depends on {ask.alias} = {ask.dep.url}; a package's own dependencies must use https:// URLs, because file:// reads the machine running ms install"
				)
			)
		}
	}
}

fn var Solver.locked_tag(repo String, bucket Bucket, members List[Ask]) String? {
	prefix := f"{repo}@"

	for entry in self.request.old {
		id := id_of_spec(entry.spec)
		if id == null or not id.starts_with(
			prefix
		) { continue }

		version := entry_version(entry.clone())
		if (
			version == null
			or not bucket_equal(
				version_bucket(version.clone()),
				bucket.clone(),
			)
		) {
			continue
		}

		cut := entry.spec.split_once("#")
		if cut == null { continue }
		if tag_satisfies(members, cut.after) { return cut.after.clone() }
	}

	return null
}

fn var Solver.pick_bucket(
	repo String,
	bucket Bucket,
	wants List[Ask],
	var next List[Choice],
) Void! {
	var members = List[Ask]()
	var updating = false

	for want in wants {
		requirement := want.dep.requirement
		if requirement == null { continue }

		if bucket_equal(requirement_bucket(requirement.clone()), bucket.clone()) {
			members.append(want.clone())
			if self.request.update.contains(
				want.alias
			) { updating = true }
		}
	}

	url := wants[0].dep.url.clone()
	var locked String? = null
	if not updating {
		locked = self.locked_tag(repo, bucket.clone(), members.clone())
	}

	var reference = ""

	if locked != null {
		reference = locked or ""
	} else {
		listed := self.tags_of(url.clone())?
		reference = best(repo, bucket.clone(), members, listed)?
	}

	next.append(Choice(Group(repo.clone(), true, bucket.clone()), url, reference))
}

fn var Solver.pick_buckets(repo String, wants List[Ask], var next List[Choice]) Void! {
	var seen = List[Bucket]()

	for want in wants {
		requirement := want.dep.requirement
		if requirement == null { continue }

		bucket := requirement_bucket(requirement.clone())
		if not seen.any(known => bucket_equal(known.clone(), bucket.clone())) {
			seen.append(bucket.clone())
		}
	}

	ordered := seen.sorted(
		(a, b) => if a.kind != b.kind {
			number_order(a.kind, b.kind)
		} else {
			number_order(a.number, b.number)
		}
	)
	for bucket in ordered {
		self.pick_bucket(repo, bucket.clone(), wants, next)?
	}
}

fn var Solver.pick_repo(repo String, list List[Ask], var next List[Choice]) Void! {
	check_nested_https(list.clone())?

	var pins = List[Ask]()
	var wants = List[Ask]()

	for ask in list {
		if ask.dep.kind == SourceKind.Version {
			wants.append(ask.clone())
		} else {
			pins.append(ask.clone())
		}
	}

	if not pins.is_empty() and not wants.is_empty() {
		return error(
			Error(
				f"{repo} is needed at {describe_dependency(pins[0].dep.clone())} by {pins[0].asker} and at {describe_dependency(wants[0].dep.clone())} by {wants[0].asker}; use one kind of dependency for a repository, either pinned with tag or sha or by version"
			)
		)
	}

	if not pins.is_empty() {
		next.append(self.pick_pin(repo, pins)?)
		return ok(void)
	}

	self.pick_buckets(repo, wants, next)?
}

fn var Solver.choose() List[Choice]! {
	var next = List[Choice]()
	var previous = ""

	for repo in self.asks.map(ask => ask.repo.clone()).sorted((a, b) => a.compare(b)) {
		if repo == previous { continue }

		previous = repo.clone()

		list := self.asks.filter(ask => ask.repo == repo)
		self.pick_repo(repo, list, next)?
	}

	self.download_choices(next.clone())?
	return ok(next)
}

// ---- the result ----

fn Solver.choice_of(ask Ask) Choice? {
	requirement := ask.dep.requirement
	var bucket = Bucket(0, 0)
	var has_bucket = false

	if ask.dep.kind == SourceKind.Version and requirement != null {
		has_bucket = true
		bucket = requirement_bucket(requirement.clone())
	}

	group := Group(ask.repo.clone(), has_bucket, bucket)
	for choice in self.chosen {
		if group_equal(choice.group.clone(), group.clone()) { return choice.clone() }
	}
	return null
}

fn Solver.finish() Resolved! {
	var copies = List[Copy]()

	for choice in self.chosen {
		download := find_download(self.downloads, choice.url, choice.reference)
		if download == null { continue }

		id := choice_id(choice.clone())
		entry := LockEntry(
			id.clone(),
			f"{choice.url}#{choice.reference}",
			download.fetched.entry.revision.clone(),
			download.fetched.entry.sha256.clone(),
		)
		copy := Copy(
			id.clone(),
			choice.url.clone(),
			choice.reference.clone(),
			entry,
			download.fetched.manifest.clone(),
		)
		copies = copies.filter(known => known.id != id)
		copies.append(copy)
	}

	var names = List[RootName]()

	for ask in self.asks {
		if not self.request.roots.any(root => root.name == ask.asker) { continue }

		choice := self.choice_of(ask.clone())
		if choice == null { return error(Error(f"{ask.alias} was not resolved")) }

		name := RootName(ask.alias.clone(), choice_id(choice.clone()))
		names = names.filter(known => known.alias != name.alias)
		names.append(name)
	}

	return ok(
		Resolved(
			copies.sorted((a, b) => a.id.compare(b.id)),
			names.sorted((a, b) => a.alias.compare(b.alias)),
		)
	)
}

// Resolves the dependencies of the roots.
export fn resolve(request ResolveRequest, remote Remote) Resolved! {
	var solver = Solver(request.clone(), remote.clone())

	for _round in 0..MAX_ROUNDS {
		solver.collect()

		next := solver.choose()?

		if choices_equal(next.clone(), solver.chosen.clone()) {
			for name in solver.request.update {
				if not solver.asks.any(ask => ask.alias == name) {
					return error(Error(f"--update {name}: no such dependency"))
				}
			}
			return solver.finish()
		}

		solver.chosen = next
	}

	moving := if solver.chosen.is_empty() { "a repository" } else { solver.chosen[0].group.repo.clone() }
	return error(
		Error(
			f"dependencies do not settle after {MAX_ROUNDS} rounds; the picks for {moving} keep changing, so pin one version with tag or sha"
		)
	)
}

HASH := "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
COMMIT := "0123456789abcdef0123456789abcdef01234567"

fn version_dep(name, url, requirement String) Dependency! {
	return ok(
		Dependency(
			name.clone(),
			url.clone(),
			SourceKind.Version,
			"",
			parse_requirement(requirement)?,
		)
	)
}

fn fake_remote() Remote {
	return Remote(
		url => ok(["v1.0.0", "v1.2.0", "v1.3.0-rc.1", "v2.0.0", "main"]),
		(url, reference, locked, nested) => ok(
			Fetched(
				LockEntry("", "", COMMIT.clone(), HASH.clone()),
				PackageManifest(
					"/cache",
					"/cache/ms.toml",
					"pkg",
					"src",
				),
			)
		),
	)
}

test "the highest tag in the requirement's bucket is picked" {
	var root = PackageManifest("/p", "/p/ms.toml", "app", "src")
	root.dependencies.append(
		version_dep("@a", "https://example.com/acme/a.git", "1.0")?
	)

	resolved := resolve(
		ResolveRequest([Root("the project", root)], [], []),
		fake_remote(),
	)?
	expect_equal(resolved.copies.length(), 1)?
	expect_equal(resolved.copies[0].id, "example.com/acme/a@v1.2.0")?
	expect_equal(resolved.copies[0].entry.spec, "https://example.com/acme/a.git#v1.2.0")?
	expect_equal(resolved.roots[0].alias, "@a")?
}

test "two majors of one repository get two copies" {
	var root = PackageManifest("/p", "/p/ms.toml", "app", "src")
	root.dependencies.append(
		version_dep("@a", "https://example.com/acme/a.git", "1.0")?
	)
	root.dependencies.append(
		version_dep("@a2", "https://example.com/acme/a.git", "2.0")?
	)

	resolved := resolve(
		ResolveRequest([Root("the project", root)], [], []),
		fake_remote(),
	)?
	expect_equal(resolved.copies.length(), 2)?
	expect_equal(resolved.copies[1].id, "example.com/acme/a@v2.0.0")?
}

test "a requirement no tag satisfies names the tags there are" {
	var root = PackageManifest("/p", "/p/ms.toml", "app", "src")
	root.dependencies.append(
		version_dep("@a", "https://example.com/acme/a.git", "3.0")?
	)

	failure := resolve(
		ResolveRequest([Root("the project", root)], [], []),
		fake_remote(),
	)
	expect_true(failure.is_error())?
	expect_equal(
		failure.err().message,
		"no tag of example.com/acme/a satisfies the project asks ^3.0 (tags: 1.0.0, 1.2.0, 1.3.0-rc.1, 2.0.0)",
	)?
}

test "an update name that matches no dependency is an error" {
	var root = PackageManifest("/p", "/p/ms.toml", "app", "src")
	root.dependencies.append(
		version_dep("@a", "https://example.com/acme/a.git", "1.0")?
	)

	failure := resolve(
		ResolveRequest([Root("the project", root)], [], ["@nope"]),
		fake_remote(),
	)
	expect_equal(failure.err().message, "--update @nope: no such dependency")?
}
