// conform: tags=alternatives,control-flow,faults,formatter,interpolation,lists,modules,optional,parser,stdlib-testing,stdlib-url,strings,testing,tier-stdlib,try-result
// conform: phase=parse
// conform: origin=tests/e2e/testdata/stdlib/url.ms
import (
	QueryEntry,
	Url,
	decode_component,
	encode_component,
	format_query,
	parse_query,
	parse_url from "@std/net/url.ms",
	expect_equal, expect_false, fail from "@std/test/test.ms",
)

test "URL canonicalization and relative references" {
	url := parse_url("https://EXAMPLE.com:443/a/b?q=1#fragment")?
	expect_false(url.host != "example.com" or url.port != 443)?
	expect_equal((url.format()?), "https://example.com:443/a/b?q=1#fragment")?
	expect_equal(((url.resolve("../c")?).format()?), "https://example.com:443/c")?
	expect_equal(encode_component("a b/é"), "a%20b%2F%C3%A9")?
	expect_equal((decode_component("a%20b%2F%C3%A9")?), "a b/é")?
}

test "URL query retains duplicate keys empty values and spaces" {
	entries := parse_query("a=1&a=2&empty=&space=hello+world")?
	expect_false(entries.length() != 4 or entries[3].value != "hello world")?
	expect_equal(format_query(entries), "a=1&a=2&empty=&space=hello+world")?

	limited List[QueryEntry]! := error(Error("URL: limit exceeded", kind: "EOVERFLOW"))
	expect_equal(parse_query("a=1&b=2", 1), limited)?

	invalid String! := error(Error("URL: invalid data", kind: "EBADMSG"))
	expect_equal(decode_component("%zz"), invalid)?
}

test "URL query skips empty segments" {
	expect_equal((format_query(parse_query("&a=1&&b=2&")?)), "a=1&b=2")?
	expect_false(not (parse_query("&&")?).is_empty())?

	bounded := parse_query("a=1&&b=2", 2)?
	expect_equal(bounded.length(), 2)?
}

test "URL format rejects queries that would not round trip" {
	base := parse_url("http://h/p")?
	invalid String! := error(Error("URL: invalid input", kind: "EINVAL"))

	for query in ["a#b", "a b", "%zz", "a%2"] {
		bad := Url(
			base.scheme.clone(), base.host.clone(), base.path.clone(), "",
			query.clone(), base.port
		)
		if bad.format() != invalid { return fail(f"query {query}") }
	}

	good := Url(
		base.scheme.clone(), base.host.clone(), base.path.clone(), "", "a=%41&b",
		base.port
	)
	expect_equal((good.format()?), "http://h/p?a=%41&b")?
}

test "URL parse rejects malformed hosts and queries and keeps an empty authority" {
	invalid Url! := error(Error("URL: invalid data", kind: "EBADMSG"))
	for text in ["http://host:80:80/", "http://h/p?q=a b", "http://h/p?q=%zz"] {
		if parse_url(text) != invalid { return fail(f"accepted {text}") }
	}

	empty := parse_url("http://")?
	expect_equal((empty.format()?), "http://")?
	expect_equal((parse_url(empty.format()?)?), empty)?
}

test "URL format and resolve reject invalid schemes and hostless relative paths" {
	invalid_text String! := error(Error("URL: invalid input", kind: "EINVAL"))
	invalid_url Url! := error(Error("URL: invalid input", kind: "EINVAL"))

	for scheme in [
		"", "1http", "http:", "http:other", "http/other", "http?query", "http#fragment"
	] {
		bad := Url(scheme.clone(), "host", "/path", "", null, null)
		if bad.format() != invalid_text {
			return fail(f"invalid scheme accepted: {scheme}")
		}

		expect_equal(bad.resolve("/next"), invalid_url)?
	}

	relative := Url("custom", "", "relative", "", null, null)
	expect_equal(relative.format(), invalid_text)?
	expect_equal(relative.resolve("/next"), invalid_url)?

	for text in ["custom:/path", "custom+v1.2://host/path", "file:///path", "http://"] {
		original := parse_url(text)?
		if (parse_url(original.format()?)?) != original {
			return fail(f"hierarchical URL round trip: {text}")
		}
	}

	uppercase := Url("HTTP", "host", "/path", "", null, null)
	expect_equal((parse_url(uppercase.format()?)?).scheme, "http")?
	expect_equal((uppercase.resolve("/next")?).scheme, "http")?
}

test "URLs without an authority format without one and an IPv6 zone keeps its case" {
	for text in [
		"mailto:?subject=hi", "magnet:?xt=urn:btih:c12f&dn",
		"mailto:/webmaster@example.org"
	] {
		expect_equal((parse_url(text)?).format(), ok(text))?
	}
	expect_equal((parse_url("file:///x")?).omit_host, false)?
	expect_equal((parse_url("mailto:/x")?).omit_host, true)?

	zoned := parse_url(
		"tcp://[2020::2020:20:2020:2020%25Windows%20Loves%20Spaces]:2020"
	)?
	expect_equal(zoned.host, "2020::2020:20:2020:2020%Windows Loves Spaces")?
}

test "URL keeps an empty query through parse, format and resolve" {
	for text in ["http://a/b?", "http://a/b?#f", "http://a/?", "mailto:?"] {
		expect_equal((parse_url(text)?).format(), ok(text))?
	}

	empty String? := ""
	filled String? := "x=1"
	absent String? := null
	expect_equal((parse_url("http://a/b?")?).query, empty)?
	expect_equal((parse_url("http://a/b?x=1")?).query, filled)?
	expect_equal((parse_url("http://a/b")?).query, absent)?
	expect_equal((parse_url("http://a/b")?).format(), ok("http://a/b"))?

	built := Url(
		scheme: "http", host: "a", path: "/b", fragment: "", query: "", port: null
	)
	expect_equal(built.format(), ok("http://a/b?"))?

	base := parse_url("http://a/b/c/d;p?q")?
	expect_equal((base.resolve("?")?).format(), ok("http://a/b/c/d;p?"))?
	expect_equal((base.resolve("")?).format(), ok("http://a/b/c/d;p?q"))?
}

test "A Url reads its query as entries and swaps it for new ones" {
	url := parse_url("https://example.com/s?q=a%20b&page=2&q=c")?
	entries := url.query_entries()?
	expect_equal(entries.length(), 3)?
	expect_equal(entries[0], QueryEntry("q", "a b"))?

	changed := url.with_query([QueryEntry("k", "x y"), QueryEntry("z", "&")])
	expect_equal(changed.query, "k=x+y&z=%26")?
	expect_equal(changed.host, "example.com")?
	expect_equal(url.query, "q=a%20b&page=2&q=c")?
	expect_equal((changed.format()?), "https://example.com/s?k=x+y&z=%26")?

	bare := (parse_url("https://example.com/s")?).query_entries()?
	expect_equal(bare.length(), 0)?
	expect_equal((url.with_query([])).query, null)?

	limited List[QueryEntry]! := error(Error("URL: limit exceeded", kind: "EOVERFLOW"))
	expect_equal(url.query_entries(2), limited)?
}
// expect-format: rewritten
// expect-formatted: import (
// expect-formatted: \tQueryEntry, Url, decode_component, encode_component, format_query, parse_query,
// expect-formatted: \tparse_url from "@std/net/url.ms",
// expect-formatted: \texpect_equal, expect_false, fail from "@std/test/test.ms",
// expect-formatted: )
// expect-formatted:
// expect-formatted: test "URL canonicalization and relative references" {
// expect-formatted: \turl := parse_url("https://EXAMPLE.com:443/a/b?q=1#fragment")?
// expect-formatted: \texpect_false(url.host != "example.com" or url.port != 443)?
// expect-formatted: \texpect_equal((url.format()?), "https://example.com:443/a/b?q=1#fragment")?
// expect-formatted: \texpect_equal(((url.resolve("../c")?).format()?), "https://example.com:443/c")?
// expect-formatted: \texpect_equal(encode_component("a b/é"), "a%20b%2F%C3%A9")?
// expect-formatted: \texpect_equal((decode_component("a%20b%2F%C3%A9")?), "a b/é")?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "URL query retains duplicate keys empty values and spaces" {
// expect-formatted: \tentries := parse_query("a=1&a=2&empty=&space=hello+world")?
// expect-formatted: \texpect_false(entries.length() != 4 or entries[3].value != "hello world")?
// expect-formatted: \texpect_equal(format_query(entries), "a=1&a=2&empty=&space=hello+world")?
// expect-formatted:
// expect-formatted: \tlimited List[QueryEntry]! := error(Error("URL: limit exceeded", kind: "EOVERFLOW"))
// expect-formatted: \texpect_equal(parse_query("a=1&b=2", 1), limited)?
// expect-formatted:
// expect-formatted: \tinvalid String! := error(Error("URL: invalid data", kind: "EBADMSG"))
// expect-formatted: \texpect_equal(decode_component("%zz"), invalid)?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "URL query skips empty segments" {
// expect-formatted: \texpect_equal((format_query(parse_query("&a=1&&b=2&")?)), "a=1&b=2")?
// expect-formatted: \texpect_false(not (parse_query("&&")?).is_empty())?
// expect-formatted:
// expect-formatted: \tbounded := parse_query("a=1&&b=2", 2)?
// expect-formatted: \texpect_equal(bounded.length(), 2)?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "URL format rejects queries that would not round trip" {
// expect-formatted: \tbase := parse_url("http://h/p")?
// expect-formatted: \tinvalid String! := error(Error("URL: invalid input", kind: "EINVAL"))
// expect-formatted:
// expect-formatted: \tfor query in ["a#b", "a b", "%zz", "a%2"] {
// expect-formatted: \t\tbad := Url(
// expect-formatted: \t\t\tbase.scheme.clone(), base.host.clone(), base.path.clone(), "",
// expect-formatted: \t\t\tquery.clone(), base.port
// expect-formatted: \t\t)
// expect-formatted: \t\tif bad.format() != invalid { return fail(f"query {query}") }
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tgood := Url(
// expect-formatted: \t\tbase.scheme.clone(), base.host.clone(), base.path.clone(), "", "a=%41&b",
// expect-formatted: \t\tbase.port
// expect-formatted: \t)
// expect-formatted: \texpect_equal((good.format()?), "http://h/p?a=%41&b")?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "URL parse rejects malformed hosts and queries and keeps an empty authority" {
// expect-formatted: \tinvalid Url! := error(Error("URL: invalid data", kind: "EBADMSG"))
// expect-formatted: \tfor text in ["http://host:80:80/", "http://h/p?q=a b", "http://h/p?q=%zz"] {
// expect-formatted: \t\tif parse_url(text) != invalid { return fail(f"accepted {text}") }
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tempty := parse_url("http://")?
// expect-formatted: \texpect_equal((empty.format()?), "http://")?
// expect-formatted: \texpect_equal((parse_url(empty.format()?)?), empty)?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "URL format and resolve reject invalid schemes and hostless relative paths" {
// expect-formatted: \tinvalid_text String! := error(Error("URL: invalid input", kind: "EINVAL"))
// expect-formatted: \tinvalid_url Url! := error(Error("URL: invalid input", kind: "EINVAL"))
// expect-formatted:
// expect-formatted: \tfor scheme in [
// expect-formatted: \t\t"", "1http", "http:", "http:other", "http/other", "http?query", "http#fragment"
// expect-formatted: \t] {
// expect-formatted: \t\tbad := Url(scheme.clone(), "host", "/path", "", null, null)
// expect-formatted: \t\tif bad.format() != invalid_text {
// expect-formatted: \t\t\treturn fail(f"invalid scheme accepted: {scheme}")
// expect-formatted: \t\t}
// expect-formatted:
// expect-formatted: \t\texpect_equal(bad.resolve("/next"), invalid_url)?
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \trelative := Url("custom", "", "relative", "", null, null)
// expect-formatted: \texpect_equal(relative.format(), invalid_text)?
// expect-formatted: \texpect_equal(relative.resolve("/next"), invalid_url)?
// expect-formatted:
// expect-formatted: \tfor text in ["custom:/path", "custom+v1.2://host/path", "file:///path", "http://"] {
// expect-formatted: \t\toriginal := parse_url(text)?
// expect-formatted: \t\tif (parse_url(original.format()?)?) != original {
// expect-formatted: \t\t\treturn fail(f"hierarchical URL round trip: {text}")
// expect-formatted: \t\t}
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tuppercase := Url("HTTP", "host", "/path", "", null, null)
// expect-formatted: \texpect_equal((parse_url(uppercase.format()?)?).scheme, "http")?
// expect-formatted: \texpect_equal((uppercase.resolve("/next")?).scheme, "http")?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "URLs without an authority format without one and an IPv6 zone keeps its case" {
// expect-formatted: \tfor text in [
// expect-formatted: \t\t"mailto:?subject=hi", "magnet:?xt=urn:btih:c12f&dn",
// expect-formatted: \t\t"mailto:/webmaster@example.org"
// expect-formatted: \t] {
// expect-formatted: \t\texpect_equal((parse_url(text)?).format(), ok(text))?
// expect-formatted: \t}
// expect-formatted: \texpect_equal((parse_url("file:///x")?).omit_host, false)?
// expect-formatted: \texpect_equal((parse_url("mailto:/x")?).omit_host, true)?
// expect-formatted:
// expect-formatted: \tzoned := parse_url(
// expect-formatted: \t\t"tcp://[2020::2020:20:2020:2020%25Windows%20Loves%20Spaces]:2020"
// expect-formatted: \t)?
// expect-formatted: \texpect_equal(zoned.host, "2020::2020:20:2020:2020%Windows Loves Spaces")?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "URL keeps an empty query through parse, format and resolve" {
// expect-formatted: \tfor text in ["http://a/b?", "http://a/b?#f", "http://a/?", "mailto:?"] {
// expect-formatted: \t\texpect_equal((parse_url(text)?).format(), ok(text))?
// expect-formatted: \t}
// expect-formatted:
// expect-formatted: \tempty String? := ""
// expect-formatted: \tfilled String? := "x=1"
// expect-formatted: \tabsent String? := null
// expect-formatted: \texpect_equal((parse_url("http://a/b?")?).query, empty)?
// expect-formatted: \texpect_equal((parse_url("http://a/b?x=1")?).query, filled)?
// expect-formatted: \texpect_equal((parse_url("http://a/b")?).query, absent)?
// expect-formatted: \texpect_equal((parse_url("http://a/b")?).format(), ok("http://a/b"))?
// expect-formatted:
// expect-formatted: \tbuilt := Url(
// expect-formatted: \t\tscheme: "http", host: "a", path: "/b", fragment: "", query: "", port: null
// expect-formatted: \t)
// expect-formatted: \texpect_equal(built.format(), ok("http://a/b?"))?
// expect-formatted:
// expect-formatted: \tbase := parse_url("http://a/b/c/d;p?q")?
// expect-formatted: \texpect_equal((base.resolve("?")?).format(), ok("http://a/b/c/d;p?"))?
// expect-formatted: \texpect_equal((base.resolve("")?).format(), ok("http://a/b/c/d;p?q"))?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "A Url reads its query as entries and swaps it for new ones" {
// expect-formatted: \turl := parse_url("https://example.com/s?q=a%20b&page=2&q=c")?
// expect-formatted: \tentries := url.query_entries()?
// expect-formatted: \texpect_equal(entries.length(), 3)?
// expect-formatted: \texpect_equal(entries[0], QueryEntry("q", "a b"))?
// expect-formatted:
// expect-formatted: \tchanged := url.with_query([QueryEntry("k", "x y"), QueryEntry("z", "&")])
// expect-formatted: \texpect_equal(changed.query, "k=x+y&z=%26")?
// expect-formatted: \texpect_equal(changed.host, "example.com")?
// expect-formatted: \texpect_equal(url.query, "q=a%20b&page=2&q=c")?
// expect-formatted: \texpect_equal((changed.format()?), "https://example.com/s?k=x+y&z=%26")?
// expect-formatted:
// expect-formatted: \tbare := (parse_url("https://example.com/s")?).query_entries()?
// expect-formatted: \texpect_equal(bare.length(), 0)?
// expect-formatted: \texpect_equal((url.with_query([])).query, null)?
// expect-formatted:
// expect-formatted: \tlimited List[QueryEntry]! := error(Error("URL: limit exceeded", kind: "EOVERFLOW"))
// expect-formatted: \texpect_equal(url.query_entries(2), limited)?
// expect-formatted: }
