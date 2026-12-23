// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	JsonValue, parse as parse_json from "@std/data/json.ms",
	decode_jpeg from "@std/image/jpeg.ms",
	HttpMethod, HttpRequest, headers, text from "@std/net/http.ms",
	Router from "@std/net/router.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
	RenderOptions, Template, compile, render from "@std/text/template.ms",
	Timestamp from "@std/time.ms",
)

test "Timestamp.format normalizes out-of-range nanos like calendar" {
	over := Timestamp(seconds: 1700000000, nanos: 2500000000)
	norm_over := Timestamp(seconds: 1700000002, nanos: 500000000)
	expect_equal(
		over.format("YYYY-MM-DD HH:mm:ss.SSS ZZ", "UTC")?,
		norm_over.format("YYYY-MM-DD HH:mm:ss.SSS ZZ", "UTC")?
	)?

	under := Timestamp(seconds: 1700000000, nanos: -250000000)
	norm_under := Timestamp(seconds: 1699999999, nanos: 750000000)
	expect_equal(
		under.format("YYYY-MM-DD HH:mm:ss.SSS ZZ", "UTC")?,
		norm_under.format("YYYY-MM-DD HH:mm:ss.SSS ZZ", "UTC")?
	)?
}

test "template tokenizer ignores }} inside quoted strings and comments" {
	d := parse_json("{\"x\":\"ok\"}")?
	expect_equal(render("a{{ \"}}\" }}b", d)?, "a}}b")?
	expect_equal(render("{{ \"a\\\"}}b\" }}", d)?, "a\"}}b")?
	expect_equal(render("{{ \"a\\\\\" }}", d)?, "a\\")?
	expect_equal(render("{{ \"{{}}\" }}", d)?, "{{}}")?
	expect_equal(render("x{{# \"unclosed quote }}y", d)?, "xy")?
	expect_equal(render("x{{- # \"unclosed -}}y", d)?, "xy")?
	expect_equal(render("{{ -1 }}", d)?, "-1")?
}

test "template max_depth counts only partial includes, not if or for blocks" {
	d := parse_json("{\"xs\":[1]}")?
	var src = "{{ include \"p\" }}"
	for unused in 0..8 {
		src = "{{ if true }}{{ for i in xs }}" + src + "{{ end }}{{ end }}"
	}

	var partials = Map[String, Template]()
	partials.add("p", compile("ok")?)
	partials.add("outer", compile("{{ include \"p\" }}")?)

	page := compile(src)?
	expect_equal(
		page.render(d, RenderOptions(partials: partials.clone(), max_depth: 1))?, "ok"
	)?

	// max_depth: 0 forbids any include.
	err0 := expect_error(
		compile("{{ include \"p\" }}")?.render(
			d, RenderOptions(partials: partials.clone(), max_depth: 0)
		)
	)?
	expect_equal(err0.kind, "EOVERFLOW")?

	// max_depth: 1 allows one include level and rejects a nested second level.
	err2 := expect_error(
		compile("{{ include \"outer\" }}")?.render(
			d, RenderOptions(partials: partials, max_depth: 1)
		)
	)?
	expect_equal(err2.kind, "EOVERFLOW")?
}

fn build_restart_fill_jpeg() Bytes {
	// 16x8 grayscale baseline JPEG with DRI=1 and three 0xFF fill bytes before RST0.
	var raw List[UInt8] = [
		0xff,
		0xd8,  // SOI
		0xff,
		0xdb,
		0x00,
		0x43,
		0x00,  // DQT table 0
	]
	for unused in 0..64 {
		raw.append(1)
	}

	// SOF0: baseline, 8-bit, height=8, width=16, 1 component
	raw.extend(
		[
			0xff, 0xc0, 0x00, 0x0b, 0x08, 0x00, 0x08, 0x00, 0x10, 0x01, 0x01, 0x11, 0x00
		]
	)

	// DRI: restart interval = 1 MCU
	raw.extend([0xff, 0xdd, 0x00, 0x04, 0x00, 0x01])

	// DHT DC 0: 1-bit code 0 -> 0x00
	raw.extend(
		[
			0xff, 0xc4, 0x00, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
		]
	)

	// DHT AC 0: 1-bit code 0 -> 0x00 (EOB)
	raw.extend(
		[
			0xff, 0xc4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
		]
	)

	// SOS + MCU0 (0x00) + 0xFF fill bytes + RST0 + MCU1 (0x00) + EOI
	raw.extend(
		[
			0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3f, 0x00, 0x00, 0xff,
			0xff, 0xff, 0xd0, 0x00, 0xff, 0xd9
		]
	)
	return Bytes(raw)
}

test "JPEG decoder accepts 0xFF fill bytes before RSTn restart markers" {
	img := decode_jpeg(build_restart_fill_jpeg())?
	expect_equal(img.width, 16)?
	expect_equal(img.height, 8)?
}

fn get_req(path &String) HttpRequest {
	return HttpRequest(
		method: HttpMethod.Get, path: path.clone(), query: "", fields: headers(),
		body: Bytes()
	)
}

test "Router.mount validates prefix on empty routers and stays atomic on failure" {
	var parent = Router()
	parent.get("/api/dup", (var ex, p) => ex.send(200, headers(), "orig".to_bytes()))?

	for bad in ["", "api", "/api/", "/a//b", "/:id/:id"] {
		err := expect_error(parent.mount(bad, Router()))?
		expect_equal(err.kind, "EINVAL")?
	}

	var child = Router()
	child.get("/ok", (var ex, p) => ex.send(200, headers(), "child".to_bytes()))?
	child.get("/dup", (var ex, p) => ex.send(200, headers(), "dup".to_bytes()))?

	dup_err := expect_error(parent.mount("/api", child))?
	expect_equal(dup_err.kind, "EEXIST")?

	// Neither /api/ok nor any partial mutation may be visible after the failed mount.
	expect_equal(parent.call(get_req("/api/ok"))?.status, 404)?

	orig := parent.call(get_req("/api/dup"))?
	expect_equal(orig.status, 200)?
	expect_equal(orig.body.decode_utf8() or "", "orig")?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
