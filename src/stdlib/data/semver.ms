import ascii_alnum, ascii_digit from "@std/internal/text/ascii.ms"

// Compares the pre-release identifiers: a release sorts after any pre-release,
// identifiers compare pairwise, and the longer list wins when the shared ones are
// equal.
fn compare_prerelease(left, right &List[String]) Int {
	if left.is_empty() and right.is_empty() { return 0 }
	if left.is_empty() { return 1 }
	if right.is_empty() { return -1 }

	count := left.length().min(right.length())

	for index in 0..count {
		order := compare_identifier(left[index], right[index])
		if order != 0 { return order }
	}

	return left.length().compare(right.length())
}

// A parsed semantic version as defined by Semantic Versioning 2.0.0.
export type Version {
	// Major version number; incremented for incompatible changes.
	major Int
	// Minor version number; incremented for compatible additions.
	minor Int
	// Patch version number; incremented for compatible fixes.
	patch Int
	// Dot-separated pre-release identifiers in input order; empty for a release
	// version.
	prerelease List[String] = []
	// Dot-separated build metadata identifiers in input order; ignored by compare.
	build List[String] = []
}

// Reports whether two versions have equal SemVer precedence (ignoring build metadata).
fn Version.equals(other &Version) Bool {
	return self.compare(other) == 0
}

// Compares two versions by SemVer precedence, returning -1, 0 or 1. Build metadata is
// ignored, and a pre-release sorts before its release (`1.0.0-rc.1` before `1.0.0`).
fn Version.compare(other &Version) Int {
	major := self.major.compare(other.major)
	if major != 0 { return major }

	minor := self.minor.compare(other.minor)
	if minor != 0 { return minor }

	patch := self.patch.compare(other.patch)
	if patch != 0 { return patch }

	return compare_prerelease(self.prerelease, other.prerelease)
}

// Formats a version as `major.minor.patch[-prerelease][+build]`.
fn Version.to_string() String {
	var text = f"{self.major}.{self.minor}.{self.patch}"
	if not self.prerelease.is_empty() { text = f"{text}-{self.prerelease.join(".")}" }
	if not self.build.is_empty() { text = f"{text}+{self.build.join(".")}" }
	return text
}

fn malformed() Error {
	return Error("semver: invalid data", kind: "EBADMSG")
}

// The three numbers of a version core; one too large for `Int` is null.
fn parse_core(core &String) List[Int?]! {
	numbers := core.split(".")
	if numbers.length() != 3 { return error(malformed()) }

	var parsed List[Int?] = []

	for part in numbers {
		scalars := part.scalar_values()
		if not all_digits(scalars) or has_leading_zero(scalars) {
			return error(malformed())
		}

		parsed.append(part.parse_int())
	}

	return ok(parsed)
}

// The dot-separated identifiers of `text`; a pre-release one may not be a number with a
// leading zero.
fn parse_identifiers(text &String, prerelease Bool) List[String]! {
	parts := text.split(".")

	for identifier in parts {
		scalars := identifier.scalar_values()
		if not valid_identifier(scalars) { return error(malformed()) }
		if prerelease and all_digits(scalars) and has_leading_zero(scalars) {
			return error(malformed())
		}
	}

	return ok(parts.clone())
}

// Parses strict Semantic Versioning 2.0.0 text. A leading `v` or surrounding space is
// rejected with kind `EBADMSG`, like any other malformed text. A numeric part too large
// for `Int` returns kind `ERANGE`.
export fn parse(text &String) Version! {
	var before_build = text.clone()
	var build List[String] = []
	build_split := text.split_once("+")

	if build_split != null {
		build = parse_identifiers(build_split.after, false)?
		before_build = build_split.before
	}

	var core_text = before_build.clone()
	var prerelease List[String] = []
	pre_split := before_build.split_once("-")

	if pre_split != null {
		prerelease = parse_identifiers(pre_split.after, true)?
		core_text = pre_split.before
	}

	core := parse_core(core_text)?
	major := core[0]
	minor := core[1]
	patch := core[2]
	if major == null or minor == null or patch == null {
		return error(Error("semver: value out of range", kind: "ERANGE"))
	}

	return ok(Version(
		major: major, minor: minor, patch: patch, prerelease: prerelease, build: build
	))
}

// Digits only, at least one; the caller has already rejected non-ASCII through scalar
// values.
fn all_digits(scalars &List[Int]) Bool {
	return not scalars.is_empty() and scalars.all(scalar => ascii_digit(scalar))
}

fn has_leading_zero(scalars &List[Int]) Bool {
	return scalars.length() > 1 and scalars[0] == 48
}

// ASCII letters, digits and hyphen, at least one.
fn valid_identifier(scalars &List[Int]) Bool {
	return (
		not scalars.is_empty()
		and scalars.all(scalar => ascii_alnum(scalar) or scalar == 45)
	)
}

// Numeric identifiers sort numerically and before alphanumeric ones; others sort
// bytewise.
fn compare_identifier(left, right &String) Int {
	left_numeric := all_digits(left.scalar_values())
	right_numeric := all_digits(right.scalar_values())

	if left_numeric and right_numeric {
		by_length := left.length().compare(right.length())
		if by_length != 0 { return by_length }

		return left.compare(right)
	}

	if left_numeric { return -1 }
	if right_numeric { return 1 }

	return left.compare(right)
}
