// conform: tags=stdlib-text,stdlib-testing,testing,tier-stdlib
// conform: phase=test
import (
	ByteScanner, TextScanner from "@std/text/scanner.ms",
	source_map from "@std/text/source_map.ms",
	TextWriter from "@std/text/writer.ms",
	expect_equal, expect_false, expect_null, expect_true from "@std/test/test.ms",
)

test "ByteScanner scans zero-copy views with backtracking and edge cases" {
	empty := "".to_bytes()
	var esc = ByteScanner(src: empty)
	expect_true(esc.is_done())?
	expect_equal(esc.remaining(), 0)?
	expect_null(esc.peek())?
	expect_null(esc.read_byte())?
	expect_true(esc.eat_str(""))?
	expect_false(esc.eat(b'a'))?
	expect_equal(esc.take_until_byte(b'\n').length(), 0)?

	raw := "  hello=world\nnext".to_bytes()
	hel := "hel".to_bytes()
	var sc = ByteScanner(src: raw)

	expect_false(sc.is_done())?
	expect_equal(sc.skip_while(b => b == b' '), 2)?
	expect_equal(sc.peek(), b'h')?
	expect_equal(sc.peek_at(1), b'e')?
	expect_null(sc.peek_at(9999))?

	mark := sc.checkpoint()
	expect_true(sc.eat_bytes(hel))?
	expect_false(sc.eat_str("xyz"))?
	sc.restore(mark)
	expect_true(sc.eat_str("hel"))?
	sc.restore(mark)

	key := sc.take_until_byte(b'=')
	expect_equal(key.decode_utf8() or "", "hello")?
	expect_true(sc.eat(b'='))?

	val := sc.take_while(b => b != b'\n')
	expect_equal(val.decode_utf8() or "", "world")?
	expect_equal(sc.read_byte(), b'\n')?

	four := sc.take_n(4)
	expect_true(four != null)?
	if four != null {
		expect_equal(four.decode_utf8() or "", "next")?
	}
	expect_null(sc.take_n(1))?
	expect_true(sc.is_done())?

	sc.restore(9999)
	expect_true(sc.is_done())?
}

test "TextScanner scans tokens, UTF-8 text, and CRLF/LF lines" {
	src := "  fn add(a, b)\r\n\treturn a + b\nlast"
	var sc = TextScanner(src: src)

	expect_equal(sc.skip_ascii_ws(), 2)?
	expect_true(sc.eat("fn"))?
	void sc.skip_ascii_ws()
	name := sc.take_while(b => (b >= b'a' and b <= b'z') or b == b'_')
	expect_equal(name, "add")?
	expect_true(sc.eat_byte(b'('))?

	params := sc.take_until_byte(b')')
	expect_equal(params, "a, b")?
	expect_true(sc.eat_byte(b')'))?

	rest_first := sc.take_line()
	expect_equal(rest_first, "")?
	second := sc.take_line()
	expect_equal(second, "\treturn a + b")?
	third := sc.take_line()
	expect_equal(third, "last")?
	expect_null(sc.take_line())?
	expect_true(sc.is_done())?
}

test "TextWriter formats indented blocks, joined lists, and resets cleanly" {
	var w = TextWriter(step: "  ")
	expect_true(w.is_empty())?
	w.reserve(64)
	w.block("fn sum(a, b) {", (var b) => {
		b.write("items := [")
		b.joined(["a", "b", "c"], ", ", (var out, item) => out.write(item))
		b.line("]")
		b.line()
		b.indent((var inner) => inner.line("return a + b"))
	})

	expected := "fn sum(a, b) {\n  items := [a, b, c]\n\n    return a + b\n}\n"
	expect_equal(w.text(), expected)?
	expect_equal(w.length(), expected.length())?

	w.clear()
	expect_true(w.is_empty())?
	w.line("reset")
	expect_equal(w.finish(), "reset\n")?
}

test "SourceMap maps byte offsets, tabs, empty input, and renders spans" {
	empty := source_map("empty.ms", "")
	expect_equal(empty.line_count(), 1)?
	expect_equal(empty.line_text(1), "")?
	expect_equal(empty.line_col(0).line, 1)?
	expect_equal(empty.line_col(99).column, 1)?

	src := "alpha\r\n\tbeta gamma\ndelta"
	sm := source_map("demo.ms", src)

	expect_equal(sm.line_count(), 3)?
	expect_equal(sm.line_text(1), "alpha")?
	expect_equal(sm.line_text(2), "\tbeta gamma")?
	expect_equal(sm.line_text(3), "delta")?
	expect_null(sm.line_text(0))?
	expect_null(sm.line_text(4))?

	// "gamma" starts at byte 13 ("alpha\r\n\tbeta " = 7 + 6 = 13)
	loc := sm.line_col(13)
	expect_equal(loc.line, 2)?
	expect_equal(loc.column, 7)?

	rendered := sm.render_span(13, 18, "unknown name")
	expected := "demo.ms:2:7: unknown name\n  \tbeta gamma\n  \t     ^^^^^"
	expect_equal(rendered, expected)?
}
