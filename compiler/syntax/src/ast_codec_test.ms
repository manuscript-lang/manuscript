import (
	BytesBuilder from "@std/bytes.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	ast_new from "./ast.ms",
	decode_ast, encode_ast from "./ast_codec.ms",
	parse from "./parser.ms",
	DiagNote, Diagnostic, FIX_CALL, Span from "./span.ms",
)

test "ast_codec round-trips complex Ast with new file_id and deterministic bytes" {
	src := "import Foo from \"./foo.ms\"\n\nexport COUNT Int := -9223372036854775807\nexport BIG Int := 1234567890123\n\nexport interface Stepper[T] {\n\tvar fn step(x T = 0) Int!\n}\n\nexport type Box[T] {\n\tvalue T\n}\n\nfn Box[T].get() T => self.value\n\nexport fn run(n Int) Int {\n\tx := n + 1\n\tvar acc = 0\n\tfor i in 0..x { acc += i }\n\treturn acc\n}\n"
	ast := parse(3, src)
	encoded := encode_ast(ast)
	expect_true(encoded.length() > 16)?

	decoded := decode_ast(encoded, 17)
	expect_true(decoded != null)?

	if decoded != null {
		expect_equal(decoded.tags.length(), ast.tags.length())?
		expect_equal(decoded.a.length(), ast.a.length())?
		expect_equal(decoded.b.length(), ast.b.length())?
		expect_equal(decoded.extra.length(), ast.extra.length())?
		expect_equal(decoded.ints.length(), ast.ints.length())?
		for i in 0..ast.ints.length() {
			expect_equal(decoded.ints[i], ast.ints[i])?
		}
		expect_equal(decoded.strings.items.length(), ast.strings.items.length())?
		expect_equal(decoded.decls.length(), ast.decls.length())?
		expect_equal(decoded.spans[0].file, 0)?
		if decoded.spans.length() > 1 {
			expect_equal(decoded.spans[1].file, 17)?
		}
		for entry in decoded.name_spans.entries() {
			expect_equal(entry.value.file, 17)?
		}
		for entry in decoded.let_head_spans.entries() {
			expect_equal(entry.value.file, 17)?
		}

		// Re-encoding must be byte-for-byte identical (MS_CACHE=verify invariant).
		re_encoded := encode_ast(decoded)
		expect_true(re_encoded == encoded)?
	}
}

test "ast_codec preserves INT64_MIN, inverted spans, and full Diagnostic metadata" {
	var ast = ast_new()
	int64_min := -9223372036854775807 - 1
	ast.ints.append(int64_min)
	ast.ints.append(0)
	ast.ints.append(63)
	ast.ints.append(64)
	ast.tags.append(1)
	ast.a.append(0)
	ast.b.append(0)
	ast.spans.append(Span(2, 20, 10))
	ast.diags.append(
		Diagnostic(
			phase: "parse",
			span: Span(2, 5, 12),
			message: "bad token",
			code: "MS1001",
			notes: [DiagNote(Span(2, 1, 3), "opened here")],
			has_end: true,
			has_fix: false,
			fix_span: Span(2, 5, 8),
			fix_replacement: "foo()",
			fix_kind: FIX_CALL,
			fix_literal: true,
			fix_atomic: true,
			late: true,
		)
	)

	encoded := encode_ast(ast)
	decoded := decode_ast(encoded, 9)
	expect_true(decoded != null)?

	if decoded != null {
		expect_equal(decoded.ints[0], int64_min)?
		expect_equal(decoded.ints[1], 0)?
		expect_equal(decoded.ints[2], 63)?
		expect_equal(decoded.ints[3], 64)?
		expect_equal(decoded.spans[1].file, 9)?
		expect_equal(decoded.spans[1].start, 20)?
		expect_equal(decoded.spans[1].end, 10)?
		expect_equal(decoded.diags.length(), 1)?

		d := decoded.diags[0]
		expect_equal(d.phase, "parse")?
		expect_equal(d.code, "MS1001")?
		expect_equal(d.span.file, 9)?
		expect_equal(d.has_end, true)?
		expect_equal(d.has_fix, false)?
		expect_equal(d.fix_kind, FIX_CALL)?
		expect_equal(d.fix_span.file, 9)?
		expect_equal(d.fix_span.start, 5)?
		expect_equal(d.fix_span.end, 8)?
		expect_equal(d.fix_replacement, "foo()")?
		expect_equal(d.fix_literal, true)?
		expect_equal(d.fix_atomic, true)?
		expect_equal(d.late, true)?
		expect_equal(d.notes.length(), 1)?
		expect_equal(d.notes[0].span.file, 9)?
		expect_equal(d.notes[0].message, "opened here")?
	}
}

test "ast_codec rejects corrupt, bit-flipped, truncated, and oversized payloads cleanly" {
	expect_true(decode_ast("".view_bytes(), 1) == null)?
	expect_true(decode_ast("BAD_MAGIC_DATA".view_bytes(), 1) == null)?

	ast := parse(0, "fn main() Void { x := 1\n print(f\"{x}\") }\n")
	good := encode_ast(ast)

	// Truncation at every prefix fails cleanly.
	for cut in [4, 8, 12, good.length() / 2, good.length() - 1] {
		expect_true(decode_ast(good.view(0, cut).clone(), 1) == null)?
	}

	// Single-byte payload bit-flip is caught by the SHA-256 trailer.
	mid := good.length() / 2
	flipped := good.with_value(
		mid,
		((good.get(mid).to_int() + 1) % 256).to_uint8() or 0,
	)
	expect_true(decode_ast(flipped, 1) == null)?

	// Trailing garbage byte fails cleanly.
	var with_extra = BytesBuilder()
	with_extra.append_bytes(good)
	with_extra.append(0)
	expect_true(decode_ast(with_extra.build(), 1) == null)?

	// Huge node_count varint (0xFFFFFFFF) fails bounds check without OOM.
	var huge = BytesBuilder()
	huge.append_bytes("MSMA".view_bytes())
	huge.append_uint32_le(1)
	huge.append(255)
	huge.append(255)
	huge.append(255)
	huge.append(255)
	huge.append(15)
	expect_true(decode_ast(huge.build(), 1) == null)?
}

test "ast_codec keeps the bench blocks and their per counts" {
	ast := parse(0, "test \"a\" {\n\tvoid 1\n}\nbench \"b\" per 7 {\n\tvoid 2\n}\n")
	decoded := decode_ast(encode_ast(ast), 4)
	expect_true(decoded != null)?

	if decoded != null {
		expect_equal(decoded.bench_decls, ast.bench_decls)?
		expect_equal(decoded.bench_per, ast.bench_per)?
		expect_equal(decoded.ints[decoded.bench_per[0].to_int()], 7)?
	}
}
