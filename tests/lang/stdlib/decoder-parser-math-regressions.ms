// conform: tags=testing,tier-io
// conform: phase=test
import (
	hex_decode from "@std/data/encoding.ms",
	HtmlNode, parse as parse_html from "@std/data/html.ms",
	parse as parse_json from "@std/data/json.ms",
	YamlValue, parse as parse_yaml from "@std/data/yaml.ms",
	decode_image from "@std/image/image.ms",
	ArchiveFormat, unpack from "@std/io/archive.ms",
	parse_rat, rat_of_int from "@std/math/big.ms",
	big_int_of_int from "@std/math/math.ms",
	HttpRequest, HttpResponse, HttpServerOptions, buffered,
	headers from "@std/net/http.ms",
	connect, serve from "@std/net/net.ms",
	expect_equal, expect_error, expect_ok, expect_true, fail from "@std/test/test.ms",
	render from "@std/text/template.ms",

	recv, send from "./support/conn.ms",
)

fn ok_route(request &HttpRequest) HttpResponse {
	return HttpResponse(status: 200, headers: headers(), body: "ok".to_bytes())
}

fn node_children(node &HtmlNode) List[HtmlNode] {
	return match node {
		Document(items) => items.clone()
		Element(_, _, _, items) => items.clone()
		_ => []
	}
}

fn find_tag(items &List[HtmlNode], want &String) HtmlNode? {
	for item in items {
		match item {
			Element(tag, _, _, _) => {
				if tag == want { return item.clone() }
			}
			_ => continue
		}
	}

	return null
}

fn body_child_count(doc &HtmlNode) UInt! {
	html := find_tag(node_children(doc), "html")
	if html == null { return error(Error("expected html element")) }

	body := find_tag(node_children(html), "body")
	if body == null { return error(Error("expected body element")) }

	return ok(node_children(body).length())
}

test "HTTP/1.1 chunked size >= 2^63 returns 400 instead of overflowing" {
	server := expect_ok(serve(
		address: "127.0.0.1:0", handler: buffered(ok_route),
		options: HttpServerOptions(timeout: 2.seconds())
	))?
	var client = expect_ok(connect(server.address(), timeout: 2.seconds()).wait())?
	expect_ok(send(
		client,
		"POST / HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n8000000000000000\r\n",
	))?

	reply := expect_ok(recv(client, 2.seconds()))?
	if reply == null { return fail("expected 400 response before close") }

	expect_true((reply.decode_utf8() or "").starts_with("HTTP/1.1 400"))?
}

test "JPEG decoder rejects truncated SOS, duplicate component IDs, and missing component scans" {
	// 1. Truncated SOS header (length 2, body == data.length()) after valid 1-comp SOF0.
	trunc_sos := hex_decode("ffd8" + "ffc0000b080001000101011100" + "ffda0002")?
	expect_equal((expect_error(decode_image(trunc_sos))?).kind, "EBADMSG")?

	// 2. Duplicate component IDs (id=1 repeated) in 3-component SOF0.
	dup_comp := hex_decode("ffd8" + "ffc00011080001000103011100011100031100" + "ffd9")?
	expect_equal((expect_error(decode_image(dup_comp))?).kind, "EBADMSG")?

	// 3. 3-component SOF0 where SOS only scans component 1 (components 2 & 3 lack data/quant).
	partial_scan := hex_decode(
		"ffd8"
		+ "ffdb004300"
		+ "01".repeat(64)
		+ "ffc4001f0000010501010101010100000000000000000102030405060708090a0b"
		+ "ffc4001f1000010501010101010100000000000000000102030405060708090a0b"
		+ "ffc00011080008000803011100021100031100"
		+ "ffda0008010100003f0000"
		+ "ffd9"
	)?
	expect_equal((expect_error(decode_image(partial_scan))?).kind, "EBADMSG")?
}

test "ZIP64 decoder rejects extreme unsigned offsets without panicking" {
	// Minimal ZIP64 EOCD + ZIP64 EOCD locator + EOCD with end.offset =
	// 0xFFFFFFFFFFFFFFFF.
	zip64_huge_offset := hex_decode(
		// ZIP64 EOCD at offset 0 (56 bytes): sig=06064b50, size=44, ...
		// offset=ffffffffffffffff
		"504b0606"
		+ "2c00000000000000"
		+ "2d002d00"
		+ "0000000000000000"
		+ "0000000000000000"
		+ "0000000000000000"
		+ "0000000000000000"
		+ "ffffffffffffffff"
		// ZIP64 EOCD locator at offset 56 (20 bytes): sig=07064b50, disk=0, eocd_off=0,
		// disks=1
		+ "504b0607"
		+ "00000000"
		+ "0000000000000000"
		+ "01000000"
		// Classic EOCD at offset 76 (22 bytes): sig=06054b50,
		// counts/size/offset=ffffffff
		+ "504b0506"
		+ "00000000"
		+ "ffff"
		+ "ffff"
		+ "ffffffff"
		+ "ffffffff"
		+ "0000"
	)?
	expect_equal(
		(expect_error(unpack(zip64_huge_offset, ArchiveFormat.Zip))?).kind, "EBADMSG"
	)?

	// Central directory entry with ZIP64 local offset = 0xFFFFFFFFFFFFFFFF and positive
	// base shift.
	zip64_shifted_overflow := hex_decode(
		// 1-byte preamble so base = 1 (at=1, end.offset=0)
		"00"
		// Central directory header at offset 1 (46 + 1 + 12 = 59 bytes): name="a",
		// extra=ZIP64(tag=0001, len=8, local_offset=ffffffffffffffff),
		// local_off_u32=ffffffff
		+ "504b0102"
		+ "2d002d00"
		+ "0000"
		+ "0000"
		+ "00000000"
		+ "00000000"
		+ "00000000"
		+ "00000000"
		+ "0100"
		+ "0c00"
		+ "0000"
		+ "0000"
		+ "0000"
		+ "00000000"
		+ "ffffffff"
		+ "61"
		+ "01000800ffffffffffffffff"
		// Classic EOCD at offset 60: records=1, cd_size=59 (0x3b), cd_offset=0
		+ "504b0506"
		+ "00000000"
		+ "0100"
		+ "0100"
		+ "3b000000"
		+ "00000000"
		+ "0000"
	)?
	expect_equal(
		(expect_error(unpack(zip64_shifted_overflow, ArchiveFormat.Zip))?).kind,
		"EBADMSG"
	)?
}

test "BigInt.pow and BigRat.pow reject huge exponents for non-power-of-two bases without overflowing" {
	max_i := 9223372036854775807
	min_i := -9223372036854775807 - 1
	expect_equal((expect_error(big_int_of_int(3).pow(max_i))?).kind, "EOVERFLOW")?
	expect_equal((expect_error(rat_of_int(3).pow(max_i))?).kind, "EOVERFLOW")?
	expect_equal((expect_error(rat_of_int(3).pow(min_i))?).kind, "EOVERFLOW")?
	expect_equal((expect_error(parse_rat("1/3")?.pow(min_i))?).kind, "EOVERFLOW")?
}

test "HTML5 DOCTYPE quirks mode handles uppercase HTML, trailing whitespace, and public-only strict DOCTYPE" {
	// In standards mode `<table>` closes `<p>` (2 children in <body>); in quirks mode
	// it stays inside `<p>` (1 child).
	expect_equal(body_child_count(parse_html("<!DOCTYPE HTML><p><table></table>")?)?, 2)?
	expect_equal(
		body_child_count(
			parse_html(
				"<!DOCTYPE html SYSTEM \"about:legacy-compat\" ><p><table></table>"
			)?
		)?,
		2,
	)?
	expect_equal(
		body_child_count(
			parse_html(
				"<!DOCTYPE html PUBLIC \"-//W3C//DTD HTML 4.01//EN\"><p><table></table>"
			)?
		)?,
		2,
	)?

	// Missing DOCTYPE remains quirks mode.
	expect_equal(body_child_count(parse_html("<p><table></table>")?)?, 1)?
}

test "YAML 1.2 quoted mapping keys work without a space after the colon" {
	var want_a = Map[String, YamlValue]()
	want_a.add("a", YamlValue.NumberValue("1"))
	expect_equal(parse_yaml("\"a\":1")?, YamlValue.ObjectValue(want_a))?

	var want_b = Map[String, YamlValue]()
	want_b.add("b", YamlValue.StringValue("hello"))
	expect_equal(parse_yaml("'b':hello")?, YamlValue.ObjectValue(want_b))?
}

test "Template parser accepts tab and newline whitespace after block keywords" {
	d := parse_json("{\"on\":true,\"xs\":[\"a\",\"b\"]}")?
	expect_equal(render("{{ if\ton }}yes{{ end }}", d)?, "yes")?
	expect_equal(render("{{ if\non }}yes{{ end }}", d)?, "yes")?
	expect_equal(render("{{ for\nx in xs }}{{ x }}{{ end }}", d)?, "ab")?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
