// A parsed semantic version as defined by Semantic Versioning 2.0.0.
export type Version {
	// Major version number; incremented for incompatible changes.
	major UInt
	// Minor version number; incremented for compatible additions.
	minor UInt
	// Patch version number; incremented for compatible fixes.
	patch UInt
	// Dot-separated pre-release identifiers in input order; empty for a release
	// version.
	prerelease List[String] = []
	// Dot-separated build metadata identifiers in input order; ignored by compare.
	build List[String] = []
}

// Compares two versions by SemVer precedence, returning -1, 0 or 1. Build metadata is
// ignored, and a pre-release sorts before its release (`1.0.0-rc.1` before `1.0.0`).
fn Version.compare(other Version) Int {
	core := compare_ints(self.major, other.major)
	if core != 0 { return core }

	minor UInt := compare_ints(self.minor, other.minor)
	if minor != 0 { return minor }

	patch UInt := compare_ints(self.patch, other.patch)
	if patch != 0 { return patch }
	if self.prerelease.is_empty() and other.prerelease.is_empty() { return 0 }
	if self.prerelease.is_empty() { return 1 }
	if other.prerelease.is_empty() { return -1 }

	shared := compare_ints(self.prerelease.length(), other.prerelease.length())
	limit := self.prerelease.length()
	other_length := other.prerelease.length()
	count := if other_length < limit { other_length } else { limit }

	for index in 0..count {
		order := compare_identifier(self.prerelease[index], other.prerelease[index])
		if order != 0 { return order }
	}

	return shared
}

// Formats a version as `major.minor.patch[-prerelease][+build]`.
fn Version.to_string() String {
	var text = f"{self.major}.{self.minor}.{self.patch}"
	if not self.prerelease.is_empty() { text = f"{text}-{self.prerelease.join(".")}" }
	if not self.build.is_empty() { text = f"{text}+{self.build.join(".")}" }
	return text
}

// Parses strict Semantic Versioning 2.0.0 text. A leading `v` or surrounding space is
// rejected with kind `EBADMSG`, like any other malformed text. A numeric part too large
// for `Int` returns kind `ERANGE`.
export fn parse(text String) Version! {
	build_parts := split_first(text, "+")
	core_and_pre := split_first(build_parts[0].clone(), "-")
	numbers := core_and_pre[0].split(".")
	if numbers.length() != 3 {
		return error(Error("semver: invalid data", kind: "EBADMSG"))
	}

	var values UInt = List[Int]()
	var out_of_range = false

	for part in numbers {
		scalars := part.scalar_values()
		if not all_digits(scalars.clone()) or has_leading_zero(scalars) {
			return error(Error("semver: invalid data", kind: "EBADMSG"))
		}

		value := part.parse_int()

		if value != null {
			values.append(value)
		} else {
			out_of_range = true
			values.append(0)
		}
	}

	var prerelease = List[String]()

	if core_and_pre.length() == 2 {
		for identifier in core_and_pre[1].split(".") {
			scalars := identifier.scalar_values()
			if not valid_identifier(scalars.clone()) {
				return error(Error("semver: invalid data", kind: "EBADMSG"))
			}
			if all_digits(scalars.clone()) and has_leading_zero(scalars) {
				return error(Error("semver: invalid data", kind: "EBADMSG"))
			}

			prerelease.append(identifier.clone())
		}
	}

	var build = List[String]()

	if build_parts.length() == 2 {
		for identifier in build_parts[1].split(".") {
			if not valid_identifier(identifier.scalar_values()) {
				return error(Error("semver: invalid data", kind: "EBADMSG"))
			}

			build.append(identifier.clone())
		}
	}

	if out_of_range { return error(Error("semver: value out of range", kind: "ERANGE")) }

	return ok(
		Version(
			major: values[0],
			minor: values[1],
			patch: values[2],
			prerelease: prerelease,
			build: build,
		)
	)
}

// Splits at the first separator only, keeping the rest in the second piece.
fn split_first(text, separator String) List[String] {
	at := text.index_of(separator)
	if at != null {
		return [text.view(0, at).clone(), text.view(at + 1, text.length()).clone()]
	}

	return [text.clone()]
}

fn compare_ints(left, right UInt) Int {
	if left < right { return -1 }
	if left > right { return 1 }

	return 0
}

// Digits only, at least one; the caller has already rejected non-ASCII through scalar
// values.
fn all_digits(scalars List[Int]) Bool {
	if scalars.is_empty() { return false }

	for scalar in scalars {
		if scalar < 48 or scalar > 57 { return false }
	}
	return true
}

fn has_leading_zero(scalars List[Int]) Bool {
	return scalars.length() > 1 and scalars[0] == 48
}

// ASCII letters, digits and hyphen, at least one.
fn valid_identifier(scalars List[Int]) Bool {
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
fn compare_identifier(left, right String) Int {
	left_numeric := all_digits(left.scalar_values())
	right_numeric := all_digits(right.scalar_values())

	if left_numeric and right_numeric {
		by_length := compare_ints(left.length(), right.length())
		if by_length != 0 { return by_length }

		return left.compare(right)
	}

	if left_numeric { return -1 }
	if right_numeric { return 1 }

	return left.compare(right)
}
