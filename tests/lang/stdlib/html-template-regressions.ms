// conform: tags=stdlib,tier-stdlib
// conform: phase=test
import (
	HtmlNode, HtmlOptions, parse as parse_html from "@std/data/html.ms",
	JsonValue from "@std/data/json.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
	compile from "@std/text/template.ms",
)

test "html max_nodes stops active formatting element explosion early" {
	var payload = ""
	for i in 0..400 {
		payload += "<b><a>"
	}
	for i in 0..400 {
		payload += "<p>x</p>"
	}

	opts := HtmlOptions(max_nodes: 500, max_depth: 5000)
	err := expect_error(parse_html(payload, opts))?
	expect_equal(err.kind, "EOVERFLOW")?
}

test "html iterative tree conversion handles deep nesting" {
	var src = ""
	for i in 0..2500 {
		src += "<div>"
	}
	src += "ok"
	for i in 0..2500 {
		src += "</div>"
	}

	opts := HtmlOptions(max_depth: 4000, max_nodes: 10000)
	doc := parse_html(src, opts)?
	expect_true(
		match doc {
			HtmlNode.Document(_) => true
			_ => false
		}
	)?
}

test "html text coalescing handles many adjacent text chunks" {
	var src = "<p>"
	for i in 0..2000 {
		src += "a&amp;"
	}
	src += "</p>"

	doc := parse_html(src)?
	expect_true(
		match doc {
			HtmlNode.Document(_) => true
			_ => false
		}
	)?
}

test "template rejects leading-zero numbers and accepts valid RFC 8259 numbers" {
	void expect_error(compile("{{ 01 }}"))?
	void expect_error(compile("{{ 00 }}"))?
	void expect_error(compile("{{ -05 }}"))?
	void expect_error(compile("{{ 01.5 }}"))?

	t := compile("{{ 0 }}|{{ -0 }}|{{ 0.5 }}|{{ -0.5 }}|{{ 42 }}|{{ -42.25 }}")?
	out := t.render(JsonValue.ObjectValue(Map[String, JsonValue]()))?
	expect_equal(out, "0|-0|0.5|-0.5|42|-42.25")?
}
