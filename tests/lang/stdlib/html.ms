// conform: tags=testing,tier-io
// conform: phase=test
import (
	HtmlAttribute, HtmlNode, HtmlOptions, escape, parse,
	unescape from "@std/data/html.ms",
	expect_equal, expect_false, expect_not_equal, fail from "@std/test/test.ms",
	monotonic from "@std/time.ms",
)

fn children(node &HtmlNode) List[HtmlNode] {
	return match node {
		Document(items) => items.clone()
		Element(_, _, _, items) => items.clone()
		_ => []
	}
}

fn text_content(node &HtmlNode) String {
	match node {
		Text(text) => return text.clone()
		Document(items) => {
			var text = ""
			for item in items { text = f"{text}{text_content(item)}" }
			return text
		}
		Element(_, _, _, items) => {
			var text = ""
			for item in items { text = f"{text}{text_content(item)}" }
			return text
		}
		_ => return ""
	}
}

fn body_nodes(node &HtmlNode) List[HtmlNode] {
	html := children(node)[0].clone()
	return children(children(html)[1])
}

test "HTML escaping preserves Unicode and escapes all markup characters" {
	expect_equal(escape("<&>\"'"), "&lt;&amp;&gt;&#34;&#39;")?
	expect_equal(escape("é🙂"), "é🙂")?
	expect_equal(escape(""), "")?
}

test "HTML escaping finds a markup character at every offset around a vector boundary" {
	low UInt := 28
	high UInt := 70

	for size in low..high {
		for at in 0..size {
			after := size - at - 1
			expect_equal(
				escape("a".repeat(at) + "<" + "b".repeat(after)),
				"a".repeat(at) + "&lt;" + "b".repeat(after)
			)?
		}
	}
}

test "HTML parses nested elements attributes entities and comments" {
	doc := parse(
		"<DIV id='main' title='A &amp; B' hidden>Hello <b>é🙂</b> &lt;world&gt;<!--note--><br></DIV>"
	)?
	div := body_nodes(doc.clone())[0].clone()

	match div {
		Element(tag, namespace, attributes, items) => {
			expect_false(tag != "div" or namespace != "")?
			expect_false(
				(
					attributes != [
						HtmlAttribute("id", "", "main"),
						HtmlAttribute("title", "", "A & B"),
						HtmlAttribute("hidden", "", "")
					]
				)
			)?
			expect_false(
				(
					items[0] != HtmlNode.Text("Hello ")
					or items[2] != HtmlNode.Text(" <world>")
				)
			)?
			expect_equal(items[3], HtmlNode.Comment("note"))?
			expect_false(
				(
					items[4] != HtmlNode.Element(
						tag: "br", namespace: "", attributes: [], children: []
					)
				)
			)?
		}
		_ => return fail("expected element")
	}

	expect_equal(text_content(doc), "Hello é🙂 <world>")?
}

test "HTML recovers unclosed tags and inserts document and table structure" {
	doc := parse("<ul><li>one<li>two</ul><table><tr><td>cell")?
	nodes := body_nodes(doc)
	entries := children(nodes[0].clone())
	expect_false(
		(
			entries.length() != 2 or text_content(entries[0].clone()) != "one"
			or text_content(entries[1].clone()) != "two"
		)
	)?

	match children(nodes[1].clone())[0].clone() {
		Element(tag, _, _, _) => {
			expect_equal(tag, "tbody")?
		}
		_ => return fail("expected tbody")
	}

	expect_equal(text_content(nodes[1].clone()), "cell")?

	empty := parse("")?
	expect_equal(children(children(empty)[0]).length(), 2)?
}

test "HTML preserves doctypes foreign namespaces and raw script text" {
	doc := parse(
		"<!DOCTYPE html PUBLIC 'public' 'system'><!--before--><svg><a xlink:href='#icon'/></svg><script>if (a < b) x = '&amp;';</script>"
	)?
	nodes := children(doc)
	expect_false(
		(
			nodes[0] != HtmlNode.Doctype(
				name: "html", public_id: "public", system_id: "system"
			)
		)
	)?
	expect_equal(nodes[1], HtmlNode.Comment("before"))?

	body := children(children(nodes[2].clone())[1].clone())

	svg_items := match body[0] {
		Element(tag, namespace, _, items) => {
			expect_false(tag != "svg" or namespace != "svg")?
			items.clone()
		}
		_ => return fail("expected SVG")
	}

	match svg_items[0] {
		Element(_, child_namespace, attributes, _) => {
			expect_false(
				(
					child_namespace != "svg"
					or attributes[0] != HtmlAttribute("href", "xlink", "#icon")
				)
			)?
		}
		_ => return fail("expected SVG anchor")
	}

	expect_equal(text_content(body[1].clone()), "if (a < b) x = '&amp;';")?
}

test "HTML honors optional byte depth and node limits" {
	empty := parse("")?
	expect_equal(
		(parse("", HtmlOptions(max_bytes: 0, max_depth: 2, max_nodes: 4))?), empty
	)?
	expect_equal((parse("é", HtmlOptions())?), (parse("é")?))?

	limited HtmlNode! := error(Error("HTML: limit exceeded", kind: "EOVERFLOW"))
	expect_equal(parse("é", HtmlOptions(max_bytes: 1)), limited)?
	expect_equal(parse("", HtmlOptions(max_depth: 1)), limited)?
	expect_equal(parse("", HtmlOptions(max_nodes: 3)), limited)?
	expect_not_equal(Error("HTML: invalid data", kind: "EBADMSG").message, "")?
}

test "HTML depth limit stops deeply nested input without quadratic work" {
	// 60,000 open divs take tens of seconds when the parser only checks depth
	// afterwards.
	nested := "<div>".repeat(60000)
	started := monotonic()
	limited HtmlNode! := error(Error("HTML: limit exceeded", kind: "EOVERFLOW"))
	expect_equal(parse(nested, HtmlOptions(max_depth: 100)), limited)?

	elapsed := monotonic().difference(started).to_milliseconds()
	if elapsed > 5000 { return fail(f"depth limit took {elapsed} ms") }
}

test "HTML parse applies default limits and none lifts them" {
	nested := "<div>".repeat(20000)
	limited HtmlNode! := error(Error("HTML: limit exceeded", kind: "EOVERFLOW"))
	expect_equal(parse(nested), limited)?

	lifted := parse(nested, HtmlOptions(max_depth: null, max_nodes: null))
	expect_false(lifted.is_error())?
}

test "unescape maps overflowing numeric references to U+FFFD instead of wrapping" {
	expect_equal(unescape("&#4294967361;"), "\u{fffd}")?
	expect_equal(unescape("&#x100000041;"), "\u{fffd}")?
	expect_equal(unescape("&#99999999999999999999999"), "\u{fffd}")?
	expect_equal(unescape("&#1114111;&#1114112;"), "\u{10ffff}\u{fffd}")?
}

test "unescape decodes one-digit numeric references without a semicolon" {
	expect_equal(unescape("&#9F"), "\u{9}F")?
	expect_equal(unescape("&#1"), "\u{1}")?
	expect_equal(unescape("&#0"), "\u{fffd}")?
	expect_equal(unescape("&#x4"), "\u{4}")?
	expect_equal(unescape("&#65x"), "Ax")?
}

test "unescape keeps references without digits literal" {
	expect_equal(unescape("&#"), "&#")?
	expect_equal(unescape("&#;"), "&#;")?
	expect_equal(unescape("&#x"), "&#x")?
	expect_equal(unescape("&#xg"), "&#xg")?
	expect_equal(unescape("&#x;"), "&#x;")?
}

test "unescape maps the HTML5 nGt and nLt references to two scalars" {
	expect_equal(unescape("&nGt;"), "\u{226b}\u{20d2}")?
	expect_equal(unescape("&nLt;"), "\u{226a}\u{20d2}")?
	expect_equal(unescape("&nGtv;"), "\u{226b}\u{338}")?
}

test "HTML nodes retain heap strings after tokenizer advances" {
	comment := "comment é🙂 ".repeat(20)
	text := "text é🙂 ".repeat(20)
	tag := "custom-element-with-a-long-name"
	doc := parse(f"<!--{comment}--><{tag}>{text}</{tag}><!--{comment}-->")?
	expect_equal(children(doc)[0], HtmlNode.Comment(comment.clone()))?

	body := children(children(children(doc)[1])[1])
	expect_equal(
		body[0], HtmlNode.Element(tag.clone(), "", [], [HtmlNode.Text(text.clone())])
	)?
	expect_equal(body[1], HtmlNode.Comment(comment.clone()))?
}

test "HTML script escaped state stays escaped after non-tag less-than" {
	raw := "<!-- if (a < b) { s = \"<script></script><img onerror=1>\"; } -->"
	doc := parse(f"<script>{raw}</script>")?
	html := children(doc)[0].clone()
	head := children(html)[0].clone()
	body := children(html)[1].clone()
	expect_equal(children(body).length(), 0)?
	expect_equal(children(head).length(), 1)?

	match children(head)[0].clone() {
		Element(tag, _, _, items) => {
			expect_equal(tag, "script")?
			expect_equal(items.length(), 1)?
			expect_equal(items[0], HtmlNode.Text(raw.clone()))?
		}
		_ => return fail("expected script element")
	}
}
// expect-exit: 0
// expect-tests: passed=14 failed=0
