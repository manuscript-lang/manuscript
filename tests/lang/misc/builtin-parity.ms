// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	filled, map_from_entries from "@std/collections/collections.ms",
	big_int_of_int from "@std/math/math.ms",
	compile from "@std/regex.ms",
	expect_equal, expect_false, expect_true, fail from "@std/test/test.ms",
)

fn positive(value Int) Bool {
	return value > 0
}

fn negative(value Int) Bool {
	return value < 0
}

fn stringify(value Int) String {
	return value.to_string()
}

fn expand(value Int) List[String] {
	return [stringify(value: value), "x"]
}

fn total(accumulator, value Int) Int {
	return accumulator + value
}

fn ordered(accumulator String, value Int) String {
	return f"{accumulator}{value}"
}

fn compare(left, right Int) Int {
	if left < right { return -1 }
	if left > right { return 1 }

	return 0
}

fn common_result[T](hold result T!) &T! {
	match result {
		ok(value) => {
			return ok(value)
		}
		error(cause) => {
			return error(cause)
		}
	}
}

fn checked_expansion() Void! {
	(
		expect_false(
			not (
				common_result(
					result: filled(
						value: "a",
						count: 3,
						max_items: 3,
					)
				)? == ["a", "a", "a"]
			)
		)?
	)
	expect_equal("x".pad_start(target_length: 4, padding: "é🙂"), "é🙂éx")?
	expect_equal("x".pad_end(target_length: 4, padding: "é🙂"), "xé🙂é")?
	expect_false(not ("aba".replace(old: "a", new: "é") == "ébé"))?
	expect_false(not ("é🙂".replace(old: "", new: "-") == "-é-🙂-"))?
	expect_equal("é🙂".slice(start: 0, end: 2), "é")?
	expect_equal("é".repeat(count: 3), "ééé")?
}

test "list methods mutate explicit clones and remain typed" {
	original := [3, 1, 2, 1]
	alias := original.clone()
	expect_equal(original[-1], 1)?

	absent Int? := null
	expect_equal(original.get_or(index: -9223372036854775808, default: -1), -1)?
	expect_equal(original.get_or(index: 9223372036854775807, default: -1), -1)?
	expect_equal(original.first(), 3)?
	expect_equal(original.last(), 1)?

	empty List[Int] := []
	expect_equal(empty.first(), absent)?
	expect_equal(empty.last(), absent)?
	expect_true(empty.is_empty())?
	expect_true(not original.is_empty())?
	expect_true(original.contains(value: 2))?
	expect_true(not original.contains(value: 8))?
	expect_equal(original.index_of(value: 1), 1)?
	expect_equal(original.last_index_of(value: 1), 3)?
	expect_equal(original.index_of(value: 8), absent)?
	expect_equal(original.last_index_of(value: 8), absent)?

	var chain_1 = original.clone()
	chain_1.prepend(value: 0)
	expect_equal(chain_1, [0, 3, 1, 2, 1])?

	var chain_2 = original.clone()
	chain_2.set(index: -1, value: 9)
	expect_equal(chain_2, [3, 1, 2, 9])?

	var chain_3 = original.clone()
	chain_3.remove(index: 1)
	expect_equal(chain_3, [3, 2, 1])?
	expect_equal(original.slice(start: 1, end: 3).get(), [1, 2])?

	var chain_4 = original.clone()
	chain_4.reverse()
	expect_equal(chain_4, [1, 2, 1, 3])?
	expect_equal(original.sorted(compare: compare), [1, 1, 2, 3])?
	expect_equal([-1, 0, 2, 3].filter(predicate: positive), [2, 3])?
	expect_equal([-1, 0, 2, 3].find(predicate: positive), 2)?
	expect_equal([-1, 0, 2, 3].find_last(predicate: positive), 3)?
	expect_equal([-1, 0, 2, 3].find_index(predicate: positive), 2)?
	expect_equal([-1, 0, 2, 3].find_last_index(predicate: positive), 3)?
	expect_equal(original.find(predicate: negative), absent)?
	expect_equal(original.find_last(predicate: negative), absent)?
	expect_equal(original.find_index(predicate: negative), absent)?
	expect_equal(original.find_last_index(predicate: negative), absent)?
	expect_true(original.any(predicate: positive))?
	expect_true(original.all(predicate: positive))?
	expect_true(not original.any(predicate: negative))?
	expect_true(not original.all(predicate: negative))?
	expect_true(not empty.any(predicate: positive))?
	expect_true(empty.all(predicate: positive))?

	var observed_original List[Int] = []
	original.for_each(
		fn(value) Void {
			observed_original.append(value)
		}
	)
	expect_equal(observed_original, original)?
	expect_equal(original.map(transform: stringify), ["3", "1", "2", "1"])?
	expect_true(
		(
			original.map[String](transform: stringify).join(
				separator: ","
			) == "3,1,2,1"
		)
	)?
	(
		expect_false(
			not (
				original.flat_map(transform: expand) == [
					"3", "x", "1", "x", "2", "x", "1", "x"
				]
			)
		)?
	)
	expect_equal(original.fold(initial: 0, step: total), 7)?
	expect_equal(original.fold_right(initial: "", step: ordered), "1213")?

	convert := original.map[String]
	expect_equal(convert(transform: stringify), ["3", "1", "2", "1"])?

	var reversing = original.clone()
	reverse := reversing.reverse
	reverse()
	expect_equal(reversing, [1, 2, 1, 3])?

	reduce := original.fold[Int]
	expect_equal(reduce(initial: 0, step: total), 7)?

	var chain_5 = original.clone()
	chain_5.splice(start: 1, delete_count: 2, replacement: [8, 9, 10])
	expect_false(not (chain_5 == [3, 8, 9, 10, 1]))?

	var chain_6 = original.clone()
	chain_6.fill(value: 0, start: 1, end: 3)
	(expect_equal(chain_6, [3, 0, 0, 1])?)

	var chain_7 = original.clone()
	chain_7.copy_within(target: 1, start: 0, end: 3)
	(expect_equal(chain_7, [3, 3, 1, 2])?)
	expect_equal(original.keys(), [0, 1, 2, 3])?
	expect_equal(original.entries()[0], ListEntry(index: 0, value: 3))?
	expect_equal(original.to_set().values(), [3, 1, 2])?
	expect_equal(
		[[1, 2], [], [3]].flat_map(transform: value => value.clone()),
		[1, 2, 3],
	)?
	expect_equal(alias, [3, 1, 2, 1])?
}

test "map enumeration, merge, and clear preserve insertion order" {
	var original = Map[String, Int]()
	original.add(key: "a", value: 1)
	original.add(key: "b", value: 2)

	var other = Map[String, Int]()
	other.add(key: "b", value: 3)
	other.add(key: "c", value: 4)

	var merged = original.clone()
	merged.merge(other: other.clone())
	expect_equal(merged.keys(), ["a", "b", "c"])?
	expect_equal(merged.values(), [1, 3, 4])?
	(
		expect_false(
			not (
				merged.entries() == [
					MapEntry(key: "a", value: 1),
					MapEntry(key: "b", value: 3),
					MapEntry(key: "c", value: 4),
				]
			)
		)?
	)
	expect_equal(map_from_entries(entries: merged.entries()), merged)?
	(
		expect_false(
			not (
				map_from_entries(
					entries: [
						MapEntry(key: "a", value: 1),
						MapEntry(key: "a", value: 2),
					]
				).values() == [2]
			)
		)?
	)

	var observed_keys List[String] = []
	var observed_values List[Int] = []

	merged.for_each(
		(key, value) => {
			observed_keys.append(key.clone())
			observed_values.append(value)
		}
	)

	expect_equal(observed_keys, merged.keys())?
	expect_equal(observed_values, merged.values())?

	get_keys := merged.keys
	expect_equal(get_keys(), ["a", "b", "c"])?

	var chain_1 = original.clone()
	chain_1.clear()
	expect_equal(chain_1.length(), 0)?
	expect_equal(original.values(), [1, 2])?
	expect_equal(other.values(), [3, 4])?
}

test "set algebra and enumeration preserve source values" {
	left := [1, 2, 3].to_set()
	right := [3, 4].to_set()
	expect_equal(left.union(other: right).values(), [1, 2, 3, 4])?
	expect_equal(left.intersection(other: right).values(), [3])?
	expect_equal(left.difference(other: right).values(), [1, 2])?
	expect_equal(left.symmetric_difference(other: right).values(), [1, 2, 4])?
	expect_true([3].to_set().is_subset_of(other: left))?
	expect_true(left.is_superset_of(other: [1, 3].to_set()))?
	expect_true(not left.is_subset_of(other: right))?
	expect_true(not right.is_superset_of(other: left))?
	expect_true(left.is_disjoint_from(other: [5].to_set()))?
	expect_true(not left.is_disjoint_from(other: right))?

	empty := Set[Int]()
	expect_true(empty.is_subset_of(other: left))?
	expect_true(left.is_superset_of(other: empty))?
	expect_true(empty.is_disjoint_from(other: left))?

	var observed_left List[Int] = []
	left.for_each(
		fn(value) Void {
			observed_left.append(value)
		}
	)
	expect_equal(observed_left, left.values())?

	var chain_8 = left.clone()
	chain_8.clear()
	expect_equal(chain_8, empty)?
	expect_equal(left.values(), [1, 2, 3])?
}

test "string methods use Unicode scalars" {
	expect_equal("é🙂é".view(start: -2, end: 8), "é")?
	expect_equal("é🙂é".scalar_at(offset: 2), 128578)?

	_missing String? := null
	expect_equal("".scalar_at(offset: 0, default: 63), 63)?
	expect_equal("é".scalar_at(offset: -9223372036854775808, default: 63), 63)?
	expect_equal("é".scalar_at(offset: 1, default: 63), 63)?
	expect_equal("é🙂é".index_of(value: "🙂"), 2)?
	expect_equal("é🙂é".last_index_of(value: "é"), 6)?
	expect_equal("é🙂é".last_index_of(value: ""), 8)?
	expect_equal("é🙂é".index_of(value: ""), 0)?

	absent Int? := null
	expect_equal("é🙂é".index_of(value: "z"), absent)?
	expect_equal("é🙂é".last_index_of(value: "z"), absent)?
	expect_equal("é🙂é".slice(start: 2, end: 8), "🙂é")?
	expect_equal("é🙂é".slice(start: 1, end: 8), "🙂é")?
	expect_equal("é🙂é".slice(start: 2, end: 1), "")?
	expect_equal("é🙂é".slice(start: -99, end: 1), "")?
	expect_equal("é🙂".scalar_length(), 2)?
	expect_equal("é🙂".scalar_values(), [233, 128578])?
	expect_equal("\t hello \n".trim(), "hello")?
	expect_equal("\t hello \n".trim_start(), "hello \n")?
	expect_equal("\t hello \n".trim_end(), "\t hello")?
	expect_equal("éAb".upper(), "ÉAB")?
	expect_equal("ÉAB".lower(), "éab")?
	expect_true("abc".contains(value: "b"))?
	expect_true("abc".starts_with(prefix: "ab"))?
	expect_true("abc".ends_with(suffix: "bc"))?
	expect_equal("a,b,c".split(separator: ","), ["a", "b", "c"])?
	expect_equal("aba".replace_first(old: "a", new: "x"), "xba")?

	strip := " hello ".trim
	expect_equal(strip(), "hello")?

	match checked_expansion() {
		ok(_) => {
			_completed := void
		}
		error(cause) => {
			return fail(message: cause.message)
		}
	}
}

test "bytes have analogous immutable operations" {
	data := Bytes([1, 2, 3, 2])
	expect_equal(data.get(index: -1), 2)?

	missing Int? := null
	expect_equal(data.get_or(index: -9223372036854775808, default: 255), 255)?
	expect_true(data.contains(value: Bytes([2, 3])))?
	expect_equal(data.index_of(value: Bytes([2])), 1)?
	expect_equal(data.last_index_of(value: Bytes([2])), 3)?
	expect_equal(data.index_of(value: Bytes([9])), missing)?
	expect_true(data.starts_with(prefix: Bytes([1, 2])))?
	expect_true(data.ends_with(suffix: Bytes([3, 2])))?
	expect_equal(data.slice(start: 1, end: 3).get(), Bytes([2, 3]))?
	expect_equal(data.reversed(), Bytes([2, 3, 2, 1]))?
	expect_equal(data.with_value(index: -1, value: 255), Bytes([1, 2, 3, 255]))?
	expect_true(Bytes([]).is_empty())?
	expect_true(not data.is_empty())?
	expect_equal(data, Bytes([1, 2, 3, 2]))?
	expect_equal(255.to_hex(), "ff")?
	expect_equal(1.5.to_string(), "1.5")?
	expect_true(1.5.is_finite())?
	expect_true(not 1.5.is_nan())?
}

test "growth limits and invalid inputs return values" {
	expect_equal("abc".pad_start(target_length: 1, padding: ""), "abc")?
	expect_equal("x".pad_start(target_length: -1, padding: " "), "x")?
	expect_equal("x".pad_end(target_length: 4, padding: ""), "x")?

	list_limit List[Int]! := error(
		Error("collection: limit exceeded", kind: "EOVERFLOW")
	)
	expect_equal(filled(value: 1, count: 2, max_items: 1), list_limit)?
}

fn parity(value Int) Int {
	return value % 2
}

fn default_value(key String) Int {
	if key != "c" { return -1 }
	return 3
}

test "grouping and lazy map defaults" {
	grouped := [1, 2, 3, 4].group_by(key: parity)
	expect_equal(grouped.keys(), [1, 0])?
	expect_equal(grouped.values(), [[1, 3], [2, 4]])?

	group := [1, 2, 3, 4].group_by[Int]
	expect_equal(group(key: parity), grouped)?

	var original = Map[String, Int]()
	original.add(key: "a", value: 1)
	original.add_default(key: "a", value: 9)
	expect_equal(original, original)?

	var calls List[Int] = []

	create := fn(key String) {
		calls.append(1)
		return 0
	}

	original.add_default_from(key: "a", create: create)
	expect_equal(original, original)?

	var chain_9 = original.clone()
	chain_9.add_default(key: "b", value: 2)
	expect_equal(chain_9.values(), [1, 2])?

	var chain_10 = original.clone()
	chain_10.add_default_from(key: "c", create: default_value)
	expect_false(not (chain_10.values() == [1, 3]))?
	expect_equal(original.values(), [1])?
	expect_equal(calls.length(), 0)?
}

fn verify_text_and_numbers() Void! {
	(
		expect_equal(
			common_result(
				result: "é".normalize(form: "NFC", max_bytes: 2)
			)?,
			"é",
		)?
	)
	(
		expect_equal(
			common_result(
				result: "é".normalize(form: "NFD", max_bytes: 3)
			)?,
			"é",
		)?
	)
	expect_true(
		(
			common_result(
				result: "ﬁ".normalize(form: "NFKC", max_bytes: 2)
			)? == "fi"
		)
	)?
	expect_true(
		(
			common_result(
				result: "ﬁ".normalize(form: "NFKD", max_bytes: 2)
			)? == "fi"
		)
	)?
	expect_equal(1.5.to_fixed(digits: 3), "1.500")?
	expect_equal(1.5.to_exponential(digits: 3), "1.500e+0")?
	expect_equal(1.5.to_precision(precision: 4), "1.500")?
	expect_equal(12345.0.to_precision(precision: 3), "1.23e+4")?
	expect_equal(0.000001.to_precision(precision: 2), "0.0000010")?
}

test "normalization, empty separators, and precision formatting" {
	match verify_text_and_numbers() {
		ok(_) => {
			_completed := void
		}
		error(cause) => {
			return fail(message: cause.message)
		}
	}

	expect_equal("é🙂".split(separator: ""), ["é", "🙂"])?

	empty_texts List[String] := []
	expect_equal("".split(separator: ""), empty_texts)?
	expect_equal("é🙂".replace_first(old: "", new: "-"), "-é🙂")?
	expect_equal("".replace_first(old: "", new: "-"), "-")?
	expect_equal("é".concat(other: "🙂"), "é🙂")?

	invalid String! := error(Error("string: invalid input", kind: "EINVAL"))
	limit String! := error(Error("string: limit exceeded", kind: "EOVERFLOW"))
	expect_equal("é".normalize(form: "invalid", max_bytes: 8), invalid)?
	expect_equal("é".normalize(form: "NFD", max_bytes: 2), limit)?
}

fn verify_bigint_and_regex() Void! {
	a := big_int_of_int(value: 12)
	b := big_int_of_int(value: 5)
	expect_equal(a.add(other: b).to_string(), "17")?
	expect_equal(a.subtract(other: b).to_string(), "7")?
	expect_equal(a.multiply(other: b).to_string(), "60")?
	expect_equal((common_result(result: a.divide(other: b))?).to_int(), 2)?
	expect_equal((common_result(result: a.remainder(other: b))?).to_int(), 2)?
	expect_equal(a.compare(other: b), 1)?
	expect_equal(a.bit_and(other: b).to_int(), 4)?
	expect_equal(a.bit_or(other: b).to_int(), 13)?
	expect_equal(a.bit_xor(other: b).to_int(), 9)?

	// A Regex has one owner and no clone, so the lent part comes from a binding, not a
	// temporary.
	compiled := compile(pattern: "[0-9]+")
	compiled_view := common_result(result: compiled)
	pattern := compiled_view.get()
	expect_true(pattern.matches(text: "a12b3"))?
	(
		expect_false(
			not (
				common_result(
					result: pattern.find_all(
						text: "a12b3",
						max_matches: 2,
					)
				)? == ["12", "3"]
			)
		)?
	)
	(
		expect_false(
			not (
				common_result(
					result: pattern.replace_all(
						text: "a12b3",
						replacement: "x",
						max_bytes: 4,
					)
				)? == "axbx"
			)
		)?
	)
}

test "BigInt and Regex share function implementations with methods" {
	match verify_bigint_and_regex() {
		ok(_) => {
			_completed := void
		}
		error(cause) => {
			return fail(message: cause.message)
		}
	}
}

test "generic native methods accept omitted single-parameter labels" {
	values := [1, 2]
	expect_equal(values.map(stringify), ["1", "2"])?
	expect_equal(values.map[String](stringify), ["1", "2"])?
	expect_equal(values.flat_map(expand), ["1", "x", "2", "x"])?
	expect_equal(values.group_by(parity).keys(), [1, 0])?

	convert := values.map[String]
	expect_equal(convert(stringify), ["1", "2"])?

	var observed_values List[Int] = []
	values.for_each(
		fn(value) Void {
			observed_values.append(value)
		}
	)
	expect_equal(observed_values, values)?
}
// expect-exit: 0
// expect-tests: passed=10 failed=0
