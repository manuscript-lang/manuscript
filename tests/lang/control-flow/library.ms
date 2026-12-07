// conform: tags=control-flow,interpolation,match,modules,stdlib-archive,stdlib-binary,stdlib-bytes,stdlib-compress,stdlib-crypto,stdlib-encoding,stdlib-json,stdlib-math,stdlib-string,stdlib-testing,stdlib-url,strings,testing,tier-stdlib,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/library.ms
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	sha256 from "@std/crypto/crypto.ms",
	base64_decode, hex_decode, hex_encode from "@std/data/encoding.ms",
	JsonOptions, JsonValue, StringifyOptions, parse, stringify from "@std/data/json.ms",
	ArchiveEntry,
	ArchiveFormat,
	ArchiveOptions,
	CompressOptions,
	CompressionFormat,
	compress,
	decompress,
	pack,
	unpack from "@std/io/archive.ms",
	round, sqrt from "@std/math/math.ms",
	format_query, parse_query from "@std/net/url.ms",
	from_scalars from "@std/string.ms",
	expect_equal, expect_false, fail from "@std/test/test.ms",
)

fn twice(value Int) Int {
	return value * 2
}

fn positive(value Int) Bool {
	return value > 0
}

fn sum(accumulator, value Int) Int {
	return accumulator + value
}

fn compare(left, right Int) Int {
	if left < right {
		return -1
	}
	if left > right {
		return 1
	}

	return 0
}

fn verify_json() Void! {
	limits := JsonOptions(max_bytes: 1024, max_depth: 8, max_values: 32)
	value := parse(text: "{\"large\":9007199254740993,\"ok\":true}", options: limits)?
	(
		expect_false(
			not (
				stringify(
					value: value,
					options: StringifyOptions(max_bytes: 1024),
				)? == "{\"large\":9007199254740993,\"ok\":true}"
			)
		)?
	)
}

fn verify_encoding() Void! {
	bytes := hex_decode(text: "00ff42", max_bytes: 3)?
	expect_equal(hex_encode(data: bytes), "00ff42")?
	(
		expect_false(
			not (
				hex_encode(
					data: sha256(data: "abc".to_bytes())
				) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
			)
		)?
	)
}

fn verify_url() Void! {
	query := parse_query(text: "a=1&a=2&space=hello+world", max_entries: 3)?
	expect_equal(query.length(), 3)?
	expect_equal(format_query(entries: query), "a=1&a=2&space=hello+world")?
}

fn verify_binary() Void! {
	var out = BytesBuilder()
	out.append_int16_be(-32768)
	expect_equal((out.build().int16_be(0)?).to_int(), -32768)?
}

fn verify_compression() Void! {
	compressed := compress(
		data: "hello hello hello".to_bytes(),
		format: CompressionFormat.Gzip,
		options: CompressOptions(level: 6, max_bytes: 256),
	)?
	(
		expect_false(
			not (
				decompress(
					data: compressed,
					format: CompressionFormat.Gzip,
					max_bytes: 17,
				)? == "hello hello hello".to_bytes()
			)
		)?
	)
}

fn verify_archive() Void! {
	entries := [
		ArchiveEntry(
			path: "hello.txt",
			data: "hello".to_bytes(),
			directory: false,
		)
	]
	archive := pack(entries: entries, format: ArchiveFormat.Zip, max_bytes: 1024)?
	(
		expect_false(
			not (
				unpack(
					data: archive,
					format: ArchiveFormat.Zip,
					options: ArchiveOptions(
						max_entries: 1,
						max_entry_bytes: 5,
						max_bytes: 5,
					),
				)? == entries
			)
		)?
	)
}

test "expanded packages run through compiler" {
	match verify_json() {
		ok(_) => {
			_verified := void
		}
		error(_) => {
			return fail(message: "json failed")
		}
	}

	match verify_encoding() {
		ok(_) => {
			_verified := void
		}
		error(_) => {
			return fail(message: "encoding failed")
		}
	}

	match verify_url() {
		ok(_) => {
			_verified := void
		}
		error(_) => {
			return fail(message: "url failed")
		}
	}

	match verify_binary() {
		ok(_) => {
			_verified := void
		}
		error(_) => {
			return fail(message: "binary failed")
		}
	}

	match verify_compression() {
		ok(_) => {
			_verified := void
		}
		error(_) => {
			return fail(message: "compression failed")
		}
	}

	match verify_archive() {
		ok(_) => {
			_verified := void
		}
		error(_) => {
			return fail(message: "archive failed")
		}
	}

	expect_equal(("a,,b").split(separator: ","), ["a", "", "b"])?
	expect_equal(("é🙂").scalar_length(), 2)?
	expect_equal(("é").scalar_values(), [233])?

	text_success String! := ok("é")
	expect_equal(from_scalars(values: [233]), text_success)?
	expect_equal(sqrt(value: 9.0), 3.0)?
	expect_equal(round(value: 2.5), 3.0)?
	expect_equal(([1, 2]).map(transform: twice), [2, 4])?
	expect_equal(([-1, 3, 0, 2]).filter(predicate: positive), [3, 2])?
	expect_equal(([1, 2, 3]).fold(initial: 0, step: sum), 6)?
	expect_equal(([3, 1, 2]).sorted(compare: compare), [1, 2, 3])?

	var flipped = [1, 2]
	flipped.reverse()
	expect_equal(flipped, [2, 1])?
}

test "malformed and bounded inputs return errors" {
	failure1 Bytes! := error(Error("encoding: invalid data", kind: "EBADMSG"))
	(
		expect_equal(
			base64_decode(text: "Zh==", url_safe: false, max_bytes: 10),
			failure1,
		)?
	)

	failure2 Bytes! := error(Error("encoding: limit exceeded", kind: "EOVERFLOW"))
	expect_equal(hex_decode(text: "abcd", max_bytes: 1), failure2)?

	limits := JsonOptions(max_bytes: 100, max_depth: 2, max_values: 10)
	failure3 := parse(text: "{\"a\":1,\"a\":2}", options: limits)
	(
		expect_equal(
			failure3.err().message,
			"JSON: invalid data: line 1, column 14: duplicate object key",
		)?
	)

	failure4 JsonValue! := error(Error("JSON: limit exceeded", kind: "EOVERFLOW"))
	expect_equal(parse(text: "[[[]]]", options: limits), failure4)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
