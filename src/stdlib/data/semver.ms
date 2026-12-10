import signed from "@std/internal/runtime/count.ms"

// Compares the pre-release identifiers: a release sorts after any pre-release,
// identifiers compare pairwise, and the longer list wins when the shared ones are
// equal.
fn compare_prerelease(left, right &List[String]) Int {
	if left.is_empty() and right.is_empty() { return 0 }
	if left.is_empty() { return 1 }
	if right.is_empty() { return -1 }

	count := if right.length() < left.length() { right.length() } else { left.length() }

	for index in 0..count {
		order := compare_identifier(left[index], right[index])
		if order != 0 { return order }
	}

	return compare_ints(signed(left.length()), signed(right.length()))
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

// Compares two versions by SemVer precedence, returning -1, 0 or 1. Build metadata is
// ignored, and a pre-release sorts before its release (`1.0.0-rc.1` before `1.0.0`).
fn Version.compare(other &Version) Int {
	for pair in [
		[self.major, other.major], [self.minor, other.minor], [self.patch, other.patch]
	] {
		order := compare_ints(pair[0], pair[1])
		if order != 0 { return order }
	}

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

// The numbers of a version core and whether one was too large for `Int` (then it is 0).
type Core {
	values List[Int]
	out_of_range Bool
}

fn parse_core(core &String) Core! {
	numbers := core.split(".")
	if numbers.length() != 3 { return error(malformed()) }

	var parsed = Core(values: [], out_of_range: false)

	for part in numbers {
		scalars := part.scalar_values()
		if not all_digits(scalars.clone()) or has_leading_zero(scalars) {
			return error(malformed())
		}

		value := part.parse_int()
		if value == null { parsed.out_of_range = true }
		parsed.values.append(value or 0)
	}

	return ok(parsed)
}

// The dot-separated identifiers of `text`; a pre-release one may not be a number with a
// leading zero.
fn parse_identifiers(text &String, prerelease Bool) List[String]! {
	var identifiers = List[String]()

	for identifier in text.split(".") {
		scalars := identifier.scalar_values()
		if not valid_identifier(scalars.clone()) { return error(malformed()) }
		if prerelease and all_digits(scalars.clone()) and has_leading_zero(scalars) {
			return error(malformed())
		}

		identifiers.append(identifier.clone())
	}

	return ok(identifiers)
}

// Parses strict Semantic Versioning 2.0.0 text. A leading `v` or surrounding space is
// rejected with kind `EBADMSG`, like any other malformed text. A numeric part too large
// for `Int` returns kind `ERANGE`.
export fn parse(text &String) Version! {
	build_parts := split_first(text, "+")
	core_and_pre := split_first(build_parts[0].clone(), "-")
	core := parse_core(core_and_pre[0].clone())?
	prerelease := if core_and_pre.length() == 2 {
		parse_identifiers(core_and_pre[1].clone(), true)?
	} else {
		List[String]()
	}
	build := if build_parts.length() == 2 {
		parse_identifiers(build_parts[1].clone(), false)?
	} else {
		List[String]()
	}
	if core.out_of_range {
		return error(Error("semver: value out of range", kind: "ERANGE"))
	}

	return ok(Version(
		major: core.values[0], minor: core.values[1], patch: core.values[2],
		prerelease: prerelease, build: build
	))
}

// Splits at the first separator only, keeping the rest in the second piece.
fn split_first(text, separator &String) List[String] {
	at := text.index_of(separator)
	if at != null {
		return [text.view(0, at).clone(), text.view(at + 1, text.length()).clone()]
	}

	return [text.clone()]
}

fn compare_ints(left, right Int) Int {
	if left < right { return -1 }
	if left > right { return 1 }

	return 0
}

// Digits only, at least one; the caller has already rejected non-ASCII through scalar
// values.
fn all_digits(scalars &List[Int]) Bool {
	if scalars.is_empty() { return false }

	for scalar in scalars {
		if scalar < 48 or scalar > 57 { return false }
	}
	return true
}

fn has_leading_zero(scalars &List[Int]) Bool {
	return scalars.length() > 1 and scalars[0] == 48
}

// ASCII letters, digits and hyphen, at least one.
fn valid_identifier(scalars &List[Int]) Bool {
	if scalars.is_empty() { return false }

	for scalar in scalars {
		digit := scalar >= 48 and scalar <= 57
		upper := scalar >= 65 and scalar <= 90
		lower := scalar >= 97 and scalar <= 122
		if not (digit or upper or lower or scalar == 45) { return false }
	}

	return true
}

// Numeric identifiers sort numerically and before alphanumeric ones; others sort
// bytewise.
fn compare_identifier(left, right &String) Int {
	left_numeric := all_digits(left.scalar_values())
	right_numeric := all_digits(right.scalar_values())

	if left_numeric and right_numeric {
		by_length := compare_ints(signed(left.length()), signed(right.length()))
		if by_length != 0 { return by_length }

		return left.compare(right)
	}

	if left_numeric { return -1 }
	if right_numeric { return 1 }

	return left.compare(right)
}
