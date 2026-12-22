// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	rate_limiter from "@std/concurrency/resilience.ms",
	open, seal from "@std/crypto/crypto.ms",
	json_reader, parse as parse_json from "@std/data/json.ms",
	YamlValue, parse as parse_yaml from "@std/data/yaml.ms",
	ColorMode, Resampling, new_image from "@std/image/image.ms",
	ReadStream from "@std/io/io.ms",
	create, rotating_file_transport from "@std/log.ms",
	parse_rat from "@std/math/big.ms",
	gcd, min_int from "@std/math/math.ms",
	exists, remove, temporary_directory, write_file from "@std/os/fs.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",
	compile as compile_template from "@std/text/template.ms",
	Timestamp from "@std/time.ms",
)

type ByteChunks {
	data Bytes
	at UInt
}

fn var ByteChunks.next() Bytes?! {
	if self.at >= self.data.length() { return ok(null) }

	piece := self.data.slice(self.at, self.at + 1)?
	self.at += 1
	return ok(piece)
}

fn move ByteChunks.close() Void! {
	return ok()
}

test "json_reader and parse preserve null items for optional element types" {
	expect_equal(parse_json[Int?]("null")?, null)?
	expect_equal(parse_json[Int?]("7")?, 7)?

	var stream = json_reader[Int?](
		ReadStream[Bytes](ByteChunks("null 7 null".to_bytes(), 0))
	)
	expect_equal(stream.next()?, null)?
	expect_equal(stream.next()?, 7)?
	expect_equal(stream.next()?, null)?
}

test "gcd handles min_int when the result fits in Int" {
	expect_equal(gcd(min_int, 2), 2)?
	expect_equal(gcd(2, min_int), 2)?
	expect_equal(gcd(min_int, -4), 4)?
	expect_equal(gcd(min_int, 3), 1)?
	expect_equal(gcd(0, 0), 0)?
}

test "parse_rat returns EOVERFLOW instead of panicking on oversized decimal scales" {
	cause := expect_error(parse_rat("0." + "0".repeat(5050446)))?
	expect_equal(cause.kind, "EOVERFLOW")?
}

test "yaml handles non-ASCII anchors and aliases" {
	doc := expect_ok(parse_yaml("- &é value\n- *é\n"))?
	expect_equal(
		doc,
		YamlValue.ArrayValue(
			[YamlValue.StringValue("value"), YamlValue.StringValue("value")]
		),
	)?

	keyed := expect_ok(parse_yaml("&é: 1\n"))?
	expect_true(keyed != YamlValue.Null)?
}

test "template equality compares arrays and objects structurally and rejects malformed numbers" {
	same := compile_template("{{ if a == b }}yes{{ else }}no{{ end }}")?
	expect_equal(
		same.render(
			parse_json(
				"{\"a\":{\"x\":1,\"y\":[2.0,3]},\"b\":{\"y\":[2,3.0],\"x\":1.0}}"
			)?
		)?,
		"yes",
	)?
	expect_equal(same.render(parse_json("{\"a\":{\"x\":1},\"b\":{\"x\":2}}")?)?, "no")?
	void expect_error(compile_template("{{ 1.2.3 }}"))?
	void expect_error(compile_template("{{ 1. }}"))?
}

test "rotating_file_transport with keep 0 does not delete sibling .0 file" {
	dir := temporary_directory("ms-log-keep0")?
	log_path := f"{dir}/app.log"
	sibling := f"{log_path}.0"
	write_file(sibling, "keep me".to_bytes()).wait()?

	var transport = rotating_file_transport(log_path, max_bytes: 16, keep: 0)?
	var logger = create(transport)
	logger.info("first line that forces rotation")?
	logger.info("second line that rotates again")?
	logger.close()?
	expect_true(exists(sibling)?)?
	void remove(dir, recursive: true)
}

test "Timestamp normalizes out-of-range and negative nanoseconds" {
	expect_equal(
		Timestamp(seconds: 0, nanos: 10000000000).to_string(), "1970-01-01T00:00:10Z"
	)?
	expect_equal(
		Timestamp(seconds: 10, nanos: -500000000).to_string(), "1970-01-01T00:00:09.5Z"
	)?

	cal := Timestamp(seconds: 10, nanos: -1).calendar("UTC")?
	expect_equal(cal.second, 9)?
	expect_equal(cal.nanosecond, 999999999)?
}

test "rate_limiter clamps sub-nanosecond intervals so stamp advances" {
	var limiter = rate_limiter(count: 2000000000, burst: 2)?
	expect_true(limiter.try_acquire())?
	expect_true(limiter.try_acquire())?
}

test "bilinear resize and AEAD AAD round-trip cleanly" {
	img := new_image(4, 4, ColorMode.Rgba)?
	resized := img.resize(8, 8, method: Resampling.Bilinear)?
	expect_equal(resized.width, 8)?
	expect_equal(resized.height, 8)?

	key := "0123456789abcdef".to_bytes()
	nonce := "123456789012".to_bytes()
	aad := "associated-header".to_bytes()
	sealed := seal(key, nonce, "hello".to_bytes(), aad)?
	opened := open(key, nonce, sealed, aad)?
	expect_equal(opened.decode_utf8() or "", "hello")?
	void expect_error(open(key, nonce, sealed, "wrong".to_bytes()))?
}
// expect-exit: 0
// expect-tests: passed=9 failed=0
