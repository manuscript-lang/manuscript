// Versions and the requirements a dependency names, as Cargo reads them, on top of
// `@std/data/semver.ms`.
//
// A requirement is a version of one to three numbers, optionally behind `^` (the
// default), `~` or `=`. Requirements that could span incompatible releases (`^0`,
// `^0.0`) are rejected, so every requirement lies inside one bucket and one copy per
// bucket is enough.
import (
	Version, parse from "@std/data/semver.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

// The versions that may share one copy: `1.x` for a major of 1 or more, `0.4.x` for a
// zero major, and one exact version for `0.0.x`.
export type Bucket {
	kind, number Int
}

export type Requirement {
	// 0 is `^`, 1 is `~` and 2 is `=`.
	op, major Int
	has_minor, has_patch Bool
	minor, patch Int
	pre List[String] = []
}

BUCKET_MAJOR := 0
BUCKET_MINOR := 1
BUCKET_PATCH := 2
REQ_CARET := 0
REQ_TILDE := 1
REQ_EXACT := 2

fn quote(text String) String => f"\"{text}\""

// `1.2.3` or `1.2.3-rc.1`, with no `v` and no build metadata.
export fn parse_version(text String) Version! {
	bad := f"{quote(text)} is not a version; write three numbers such as 1.2.3 (a suffix such as -rc.1 is allowed)"
	if text.contains("+") { return error(Error(bad)) }

	parsed := parse(text)
	if parsed.is_error() { return error(Error(bad)) }

	return ok(parsed.get())
}

// The version a git tag names: `v1.4.2` and `1.4.2` both name 1.4.2; anything else
// names none.
export fn version_of_tag(tag String) Version? {
	name := if tag.starts_with("v") {
		tag.slice(1, tag.length())
	} else {
		tag.clone()
	}
	parsed := parse_version(name)
	if parsed.is_error() { return null }

	return parsed.get()
}

export fn version_bucket(version Version) Bucket {
	if version.major > 0 { return Bucket(BUCKET_MAJOR, version.major) }
	if version.minor > 0 { return Bucket(BUCKET_MINOR, version.minor) }

	return Bucket(BUCKET_PATCH, version.patch)
}

export fn bucket_equal(a, b Bucket) Bool => a.kind == b.kind and a.number == b.number

fn all_digits(text String) Bool {
	if text.is_empty() { return false }

	bytes := text.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i).to_int()
		if b < 48 or b > 57 { return false }
	}

	return true
}

// A decimal number without a leading zero that fits in `Int`.
fn number(part String) Int? {
	if not all_digits(part) { return null }
	if part.length() > 1 and part.starts_with(
		"0"
	) { return null }

	return part.parse_int()
}

fn requirement_error(text, why String) Error {
	return Error(f"{quote(text)} is not a version requirement: {why}")
}

export fn parse_requirement(text String) Requirement! {
	var op = REQ_CARET
	var rest = text.clone()

	if text.starts_with("^") or text.starts_with("~") or text.starts_with("=") {
		op = if text.starts_with("^") {
			REQ_CARET
		} else if text.starts_with("~") {
			REQ_TILDE
		} else {
			REQ_EXACT
		}
		rest = text.slice(1, text.length())
	}

	var numbers = rest.clone()
	var pre = List[String]()
	cut := rest.split_once("-")

	if cut != null {
		numbers = cut.before.clone()
		pre = cut.after.split(".").clone()
		for id in pre {
			if (
				id.is_empty()
				or id.contains_any("_.+ ")
				or (
					all_digits(id)
					and id.length() > 1
					and id.starts_with("0")
				)
			) {
				return error(
					requirement_error(
						text,
						"the suffix after - is not a pre-release name",
					)
				)
			}
		}
	}

	parts := numbers.split(".")
	bad := requirement_error(
		text,
		"write one to three numbers such as 1, 1.2 or 1.2.3, with an optional ^, ~ or =",
	)
	if parts.length() > 3 { return error(bad) }

	var values = [0, 0, 0]

	for i in 0..parts.length() {
		value := number(parts[i])
		if value == null { return error(bad) }

		values[i] = value
	}

	requirement := Requirement(
		op,
		values[0],
		parts.length() > 1,
		parts.length() > 2,
		values[1],
		values[2],
		pre.clone(),
	)
	if not pre.is_empty() and not requirement.has_patch {
		return error(requirement_error(text, "a pre-release needs all three numbers"))
	}

	// A zero major makes the next number the compatibility boundary, so it must be
	// there.
	if requirement.major == 0 and not requirement.has_minor {
		return error(
			requirement_error(
				text,
				"0 alone covers incompatible releases; write 0.4 or 0.4.1",
			)
		)
	}
	if requirement.major == 0 and requirement.minor == 0 and not requirement.has_patch {
		return error(
			requirement_error(
				text,
				"0.0 alone covers incompatible releases; write 0.0.3",
			)
		)
	}

	return ok(requirement)
}

export fn requirement_bucket(requirement Requirement) Bucket {
	if requirement.major > 0 { return Bucket(BUCKET_MAJOR, requirement.major) }
	if requirement.has_minor and requirement.minor > 0 {
		return Bucket(BUCKET_MINOR, requirement.minor)
	}

	return Bucket(
		BUCKET_PATCH,
		if requirement.has_patch { requirement.patch } else { 0 },
	)
}

export fn requirement_matches(requirement Requirement, version Version) Bool {
	if not version.prerelease.is_empty() and requirement.pre.is_empty() { return false }
	if not bucket_equal(
		version_bucket(version.clone()),
		requirement_bucket(requirement.clone()),
	) {
		return false
	}

	floor := Version(
		requirement.major,
		if requirement.has_minor { requirement.minor } else { 0 },
		if requirement.has_patch { requirement.patch } else { 0 },
		requirement.pre.clone(),
	)
	order := version.compare(floor)
	if order < 0 { return false }

	if requirement.op == REQ_EXACT {
		if requirement.has_minor and requirement.has_patch { return order == 0 }
		if requirement.has_minor { return version.minor == requirement.minor }

		return true
	}

	if requirement.op == REQ_TILDE {
		return not requirement.has_minor or version.minor == requirement.minor
	}

	// Inside the bucket, a caret on a fully written 0.0.x is that one version.
	return (
		requirement.major != 0
		or not (requirement.has_minor and requirement.minor == 0)
		or order == 0
	)
}

// The form error messages use: `^1.2`, `~1.2.3`, `=0.4.1`.
export fn requirement_text(requirement Requirement) String {
	op := if requirement.op == REQ_CARET {
		"^"
	} else if requirement.op == REQ_TILDE {
		"~"
	} else {
		"="
	}
	var text = f"{op}{requirement.major}"
	if requirement.has_minor { text = f"{text}.{requirement.minor}" }
	if requirement.has_patch { text = f"{text}.{requirement.patch}" }
	if not requirement.pre.is_empty() { text = f"{text}-{requirement.pre.join(".")}" }
	return text
}

test "versions parse strictly and tags name versions" {
	expect_true(parse_version("1.2.3-rc.1").is_ok())?
	expect_true(parse_version("1.2").is_error())?
	expect_true(parse_version("1.2.3+b").is_error())?
	expect_true(version_of_tag("v1.4.2") != null)?
	expect_true(version_of_tag("1.4.2") != null)?
	expect_true(version_of_tag("main") == null)?
}

test "requirements stay inside one bucket" {
	var req = parse_requirement("1.2")?
	expect_true(requirement_matches(req.clone(), parse_version("1.9.0")?))?
	expect_true(not requirement_matches(req.clone(), parse_version("2.0.0")?))?
	expect_true(not requirement_matches(req.clone(), parse_version("1.1.9")?))?
	req = parse_requirement("~1.2.3")?
	expect_true(requirement_matches(req.clone(), parse_version("1.2.9")?))?
	expect_true(not requirement_matches(req.clone(), parse_version("1.3.0")?))?
	req = parse_requirement("0.4")?
	expect_true(requirement_matches(req.clone(), parse_version("0.4.7")?))?
	expect_true(not requirement_matches(req.clone(), parse_version("0.5.0")?))?
	req = parse_requirement("=0.0.3")?
	expect_true(requirement_matches(req.clone(), parse_version("0.0.3")?))?
	expect_true(not requirement_matches(req.clone(), parse_version("0.0.4")?))?
	req = parse_requirement("1.0.0")?
	expect_true(not requirement_matches(req.clone(), parse_version("1.1.0-rc.1")?))?
}

test "incompatible requirements are rejected with their spelling" {
	expect_true(parse_requirement("0").is_error())?
	expect_true(parse_requirement("0.0").is_error())?
	expect_true(parse_requirement("1.2.3.4").is_error())?
	expect_true(parse_requirement("1.2-rc.1").is_error())?
	expect_equal(requirement_text(parse_requirement("1.2")?), "^1.2")?
	expect_equal(requirement_text(parse_requirement("=0.4.1")?), "=0.4.1")?
}
