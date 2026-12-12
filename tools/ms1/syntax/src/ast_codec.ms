// Pure compact binary `.msmod` v4 codec for parsed per-file `Ast` values.
// Format: "MSMA" + version(u32 LE = 4) + graph header (`has_diags`, verbatim
// `import_paths`, `intrinsic_specs`) + ULEB128 SoA columns + sorted span maps + 8-byte
// SHA-256 integrity trailer. `file_id` is omitted from spans on disk and stamped
// directly during decoding, so a cached `.msmod` is reusable across any module
// ordering.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",

	Ast from "./ast.ms",
	DiagNote, Diagnostic, Span, span_none, string_table_new from "./span.ms",
)

export AST_CODEC_VERSION UInt32 := 4
AST_TRAILER_LEN Int := 8

// Lightweight graph header stored at the front of a `.msmod` v4 file so warm
// `.mslink` builds can construct the module graph without decoding the AST body.
export type AstHeader {
	has_diags Bool = false
	import_paths List[String] = []
	intrinsic_specs List[String] = []
	body_offset Int = 0
}

export type DecodedAst {
	header AstHeader
	ast Ast
}

fn put_vu32(var b &BytesBuilder, val UInt32) Void {
	var v = val.to_int()

	if v < 128 {
		b.append(v.to_uint8() or 0)
		return
	}

	while v >= 128 {
		b.append(((v % 128) + 128).to_uint8() or 0)
		v /= 128
	}

	b.append(v.to_uint8() or 0)
}

fn put_span_rel(var b &BytesBuilder, sp &Span) Void {
	put_vu32(b, sp.start)

	if sp.end >= sp.start {
		delta := (sp.end - sp.start).to_int()

		if delta < 2147483648 {
			put_vu32(b, (delta * 2).to_uint32() or 0)
			return
		}
	}

	// Fallback: odd tag 1 followed by raw `sp.end` preserves inverted or >= 2 GiB
	// spans losslessly.
	put_vu32(b, 1)
	put_vu32(b, sp.end)
}

fn put_str(var b &BytesBuilder, s &String) Void {
	raw := s.view_bytes()
	put_vu32(b, raw.length().to_uint32() or 0)
	b.append_bytes(raw)
}

fn put_str_list(var b &BytesBuilder, xs &List[String]) Void {
	put_vu32(b, xs.length().to_uint32() or 0)
	for x in xs { put_str(b, x) }
}

fn put_u32_list(var b &BytesBuilder, xs &List[UInt32]) Void {
	put_vu32(b, xs.length().to_uint32() or 0)
	for x in xs { put_vu32(b, x) }
}

fn put_span_map(var b &BytesBuilder, m &Map[UInt32, Span]) Void {
	var keys = m.keys().map(k => k)
	keys.sort((x, y) => x.to_int() - y.to_int())
	put_vu32(b, keys.length().to_uint32() or 0)

	for k in keys {
		put_vu32(b, k)

		sp := m.get(k) or span_none()
		put_span_rel(b, sp)
	}
}

// Encodes `ast` deterministically into an uncompressed binary `.msmod` v4 payload
// prefixed with its graph header (`has_diags`, verbatim `import_paths`, and
// caller-supplied `intrinsic_specs`) and followed by an 8-byte SHA-256 trailer.
export fn encode_ast(ast &Ast, intrinsic_specs &List[String] = []) Bytes {
	var b = BytesBuilder()
	b.append_bytes("MSMA".view_bytes())
	b.append_uint32_le(AST_CODEC_VERSION)
	b.append(if ast.diags.is_empty() { 0 } else { 1 })
	put_str_list(b, ast.import_paths())
	put_str_list(b, intrinsic_specs)

	nc := ast.tags.length()
	put_vu32(b, nc.to_uint32() or 0)
	b.extend(ast.tags)
	for x in ast.a { put_vu32(b, x) }
	for x in ast.b { put_vu32(b, x) }

	// Skip index 0 (always span_none sentinel).
	for i in 1..nc {
		put_span_rel(b, ast.spans[i])
	}
	put_u32_list(b, ast.extra)
	put_vu32(b, ast.ints.length().to_uint32() or 0)

	for v in ast.ints {
		if v >= 0 and v < 64 {
			b.append((v + 1).to_uint8() or 0)
		} else {
			b.append(0)
			b.append_int64_le(v)
		}
	}

	// StringTable always has "" at index 0; encode items[1..len].
	str_count := if ast.strings.items.length() > 1 {
		ast.strings.items.length() - 1
	} else {
		0
	}
	put_vu32(b, str_count.to_uint32() or 0)
	for i in 1..ast.strings.items.length().to_int_wrapping() {
		put_str(b, ast.strings.items[i])
	}
	put_u32_list(b, ast.decls)
	put_vu32(b, ast.diags.length().to_uint32() or 0)

	for d in ast.diags {
		put_str(b, d.phase)
		put_span_rel(b, d.span)
		put_str(b, d.message)
		put_str(b, d.code)

		var flags = 0
		if d.has_end { flags += 1 }
		if d.has_fix { flags += 2 }
		if d.fix_literal { flags += 4 }
		if d.fix_atomic { flags += 8 }
		if d.late { flags += 16 }
		b.append(flags.to_uint8() or 0)
		b.append(d.fix_kind)

		if d.has_fix or d.fix_kind != 0 {
			put_span_rel(b, d.fix_span)
			put_str(b, d.fix_replacement)
		}

		put_vu32(b, d.notes.length().to_uint32() or 0)

		for n in d.notes {
			put_span_rel(b, n.span)
			put_str(b, n.message)
		}
	}

	put_span_map(b, ast.name_spans)
	put_span_map(b, ast.let_head_spans)
	put_u32_list(b, ast.bench_decls)
	put_u32_list(b, ast.bench_per)
	put_u32_list(b, ast.tparam_decls)
	put_u32_list(b, ast.tparam_starts)
	put_u32_list(b, ast.tparam_counts)
	put_u32_list(b, ast.tparam_names)
	put_u32_list(b, ast.tparam_bound_counts)
	put_u32_list(b, ast.tparam_bounds)
	put_u32_list(b, ast.tparam_defaults)
	put_u32_list(b, ast.opaque_decls)
	put_u32_list(b, ast.exported_aliases)
	put_u32_list(b, ast.extern_decls)
	put_u32_list(b, ast.packed_decls)
	put_u32_list(b, ast.union_decls)
	put_u32_list(b, ast.variadic_decls)

	var link_decls = List[UInt32]()
	var link_names = List[String]()

	for e in ast.extern_link_names.entries() {
		link_decls.append(e.key)
		link_names.append(e.value.clone())
	}

	put_u32_list(b, link_decls)
	put_str_list(b, link_names)
	put_u32_list(b, ast.union_types)
	put_u32_list(b, ast.iface_method_decls)
	put_u32_list(b, ast.iface_method_modes)
	put_u32_list(b, ast.iface_method_starts)
	put_u32_list(b, ast.receiver_decls)
	put_u32_list(b, ast.receiver_param_counts)
	put_u32_list(b, ast.receiver_arg_decls)
	put_vu32(b, ast.receiver_arg_nodes.length().to_uint32() or 0)
	for grp in ast.receiver_arg_nodes { put_u32_list(b, grp) }

	payload := b.build()
	digest := HashAlgorithm.Sha256.digest(payload)
	var out = BytesBuilder()
	out.append_bytes(payload)
	out.append_bytes(digest.view(0, AST_TRAILER_LEN.to_uint64_wrapping()))
	return out.build()
}

type AstReader {
	at Int = 0
	ok Bool = true
}

fn rem_allows(data &Bytes, r &AstReader, count, min_bytes Int) Bool {
	if not r.ok or count < 0 { return false }

	rem := data.length().to_int_wrapping() - r.at
	return count <= rem / min_bytes
}

fn get_u8(data &Bytes, var r &AstReader) UInt8 {
	if not r.ok or r.at >= data.length().to_int_wrapping() {
		r.ok = false
		return 0
	}

	v := data.get(r.at.to_uint64_wrapping())
	r.at += 1
	return v
}

fn get_u32_le(data &Bytes, var r &AstReader) UInt32 {
	if not r.ok or r.at + 4 > data.length().to_int_wrapping() {
		r.ok = false
		return 0
	}

	b0 := data.get(r.at.to_uint64_wrapping()).to_int()
	b1 := data.get((r.at + 1).to_uint64_wrapping()).to_int()
	b2 := data.get((r.at + 2).to_uint64_wrapping()).to_int()
	b3 := data.get((r.at + 3).to_uint64_wrapping()).to_int()
	r.at += 4
	return (b0 + b1 * 256 + b2 * 65536 + b3 * 16777216).to_uint32() or 0
}

fn get_i64_le(data &Bytes, var r &AstReader) Int {
	if not r.ok or r.at + 8 > data.length().to_int_wrapping() {
		r.ok = false
		return 0
	}

	v := data.int64_le(r.at.to_uint64_wrapping())

	if v.is_error() {
		r.ok = false
		return 0
	}

	r.at += 8
	return v.get()
}

fn get_vu32(data &Bytes, var r &AstReader) UInt32 {
	if not r.ok or r.at >= data.length().to_int_wrapping() {
		r.ok = false
		return 0
	}

	b0 := data.get(r.at.to_uint64_wrapping()).to_int()
	r.at += 1
	if b0 < 128 { return b0.to_uint32() or 0 }

	var out = b0 - 128
	var mult = 128

	for step in 1..5 {
		if r.at >= data.length().to_int_wrapping() {
			r.ok = false
			return 0
		}

		b := data.get(r.at.to_uint64_wrapping()).to_int()
		r.at += 1

		if step == 4 and b >= 16 {
			r.ok = false
			return 0
		}

		if b < 128 {
			out += b * mult
			return out.to_uint32() or 0
		}

		out += (b - 128) * mult
		mult *= 128
	}

	r.ok = false
	return 0
}

fn get_str(data &Bytes, var r &AstReader) String {
	slen := get_vu32(data, r).to_int()

	if not r.ok or slen < 0 or slen > data.length().to_int_wrapping() - r.at {
		r.ok = false
		return ""
	}

	if slen == 0 { return "" }

	text := data.view(
		r.at.to_uint64_wrapping(), (r.at + slen).to_uint64_wrapping()
	).decode_utf8()
	r.at += slen

	if text == null {
		r.ok = false
		return ""
	}

	return text
}

fn get_u32_list(data &Bytes, var r &AstReader) List[UInt32] {
	n := get_vu32(data, r).to_int()

	if not rem_allows(data, r, n, 1) {
		r.ok = false
		return []
	}

	var out = List[UInt32]()

	for _i in 0..n {
		out.append(get_vu32(data, r))
		if not r.ok { return [] }
	}

	return out
}

fn get_span_rel(data &Bytes, var r &AstReader, file_id UInt32) Span {
	start := get_vu32(data, r)
	code := get_vu32(data, r).to_int()
	if not r.ok { return span_none() }

	if code == 1 {
		end := get_vu32(data, r)
		if not r.ok { return span_none() }

		return Span(file_id, start, end)
	}

	if (code % 2) != 0 {
		r.ok = false
		return span_none()
	}

	len := code / 2

	if start.to_int() + len > 4294967295 {
		r.ok = false
		return span_none()
	}

	return Span(file_id, start, start + (len.to_uint32() or 0))
}

fn get_span_map(data &Bytes, var r &AstReader, file_id UInt32) Map[UInt32, Span] {
	n := get_vu32(data, r).to_int()

	if not rem_allows(data, r, n, 3) {
		r.ok = false
		return Map[UInt32, Span]()
	}

	var out = Map[UInt32, Span]()

	for _i in 0..n {
		k := get_vu32(data, r)
		sp := get_span_rel(data, r, file_id)
		if not r.ok { return Map[UInt32, Span]() }

		out.add(k, sp)
	}

	return out
}

fn get_str_list(data &Bytes, var r &AstReader) List[String] {
	n := get_vu32(data, r).to_int()

	if not r.ok or not rem_allows(data, r, n, 1) {
		r.ok = false
		return []
	}

	var out = List[String](reserve: n.to_uint64_wrapping())

	for _i in 0..n {
		s := get_str(data, r)
		if not r.ok { return [] }

		out.append(s)
	}

	return out
}

// Verifies magic, `.msmod` v4 version, and the trailing 8-byte SHA-256 checksum, then
// decodes only the leading graph header (`has_diags`, `import_paths`,
// `intrinsic_specs`, and `body_offset`) without decoding the AST body.
export fn decode_ast_header(raw &Bytes) AstHeader? {
	if raw.length().to_int_wrapping() < 12 + AST_TRAILER_LEN { return null }
	if (raw.get(0) != 77 or raw.get(1) != 83 or raw.get(2) != 77 or raw.get(3) != 65) {
		return null
	}

	payload_len := raw.length().to_int_wrapping() - AST_TRAILER_LEN
	data := raw.view(0, payload_len.to_uint64_wrapping())
	var r = AstReader(at: 4, ok: true)
	ver := get_u32_le(data, r)
	if not r.ok or ver != AST_CODEC_VERSION { return null }

	expected_digest := HashAlgorithm.Sha256.digest(data)
	for i in 0..AST_TRAILER_LEN {
		if (
			raw.get(
				(payload_len + i).to_uint64_wrapping()
			) != expected_digest.get(i.to_uint64_wrapping())
		) {
			return null
		}
	}

	has_diags_byte := get_u8(data, r).to_int()
	if not r.ok or has_diags_byte > 1 { return null }

	import_paths := get_str_list(data, r)
	if not r.ok { return null }

	intrinsic_specs := get_str_list(data, r)
	if not r.ok or r.at >= payload_len { return null }

	return AstHeader(
		has_diags: has_diags_byte == 1, import_paths: import_paths,
		intrinsic_specs: intrinsic_specs, body_offset: r.at
	)
}

// Decodes the AST body from a `.msmod` v4 payload whose magic, version, and SHA-256
// trailer were already verified by `decode_ast_header`, avoiding a redundant SHA-256
// pass on `.mslink` misses.
export fn decode_ast_verified(raw &Bytes, file_id UInt32, header &AstHeader) Ast? {
	if raw.length().to_int_wrapping() < 12 + AST_TRAILER_LEN { return null }

	payload_len := raw.length().to_int_wrapping() - AST_TRAILER_LEN
	if header.body_offset < 11 or header.body_offset >= payload_len { return null }

	data := raw.view(0, payload_len.to_uint64_wrapping())
	var r = AstReader(at: header.body_offset, ok: true)
	nc := get_vu32(data, r).to_int()
	if nc < 1 or not rem_allows(data, r, nc, 3) { return null }

	tags := data.view(
		r.at.to_uint64_wrapping(), (r.at + nc).to_uint64_wrapping()
	).values()
	r.at += nc

	var a = List[UInt32]()

	for _i in 0..nc {
		a.append(get_vu32(data, r))
		if not r.ok { return null }
	}

	var b = List[UInt32]()

	for _i in 0..nc {
		b.append(get_vu32(data, r))
		if not r.ok { return null }
	}

	var spans = List[Span]()
	spans.append(span_none())

	for _i in 1..nc {
		spans.append(get_span_rel(data, r, file_id))
		if not r.ok { return null }
	}

	extra := get_u32_list(data, r)
	if not r.ok { return null }

	n_ints := get_vu32(data, r).to_int()
	if not rem_allows(data, r, n_ints, 1) { return null }

	var ints = List[Int]()

	for _i in 0..n_ints {
		tag := get_u8(data, r).to_int()
		if not r.ok { return null }

		if tag >= 1 and tag < 65 {
			ints.append(tag - 1)
		} else if tag == 0 {
			ints.append(get_i64_le(data, r))
			if not r.ok { return null }
		} else {
			return null
		}
	}

	n_strs := get_vu32(data, r).to_int()
	if not rem_allows(data, r, n_strs, 1) { return null }

	var strings = string_table_new()

	for _i in 0..n_strs {
		s := get_str(data, r)
		if not r.ok { return null }

		id := strings.items.length().to_uint32() or 0
		strings.items.append(s.clone())
		strings.index[s] = id
	}

	decls := get_u32_list(data, r)
	if not r.ok { return null }

	n_diags := get_vu32(data, r).to_int()
	if not rem_allows(data, r, n_diags, 7) { return null }

	var diags = List[Diagnostic]()

	for _i in 0..n_diags {
		phase := get_str(data, r)
		sp := get_span_rel(data, r, file_id)
		msg := get_str(data, r)
		code := get_str(data, r)
		flags := get_u8(data, r).to_int()
		fkind := get_u8(data, r)
		if not r.ok { return null }

		has_end := (flags % 2) != 0
		has_fix := ((flags / 2) % 2) != 0
		fix_lit := ((flags / 4) % 2) != 0
		fix_atom := ((flags / 8) % 2) != 0
		late := ((flags / 16) % 2) != 0
		has_fix_data := has_fix or fkind != 0
		fix_sp := if has_fix_data { get_span_rel(data, r, file_id) } else { span_none() }
		fix_rep := if has_fix_data { get_str(data, r) } else { "" }
		n_notes := get_vu32(data, r).to_int()
		if not rem_allows(data, r, n_notes, 3) { return null }

		var notes = List[DiagNote]()

		for _ni in 0..n_notes {
			nsp := get_span_rel(data, r, file_id)
			nmsg := get_str(data, r)
			if not r.ok { return null }

			notes.append(DiagNote(nsp, nmsg))
		}

		diags.append(Diagnostic(
			phase: phase, span: sp, message: msg, code: code, notes: notes,
			has_end: has_end, has_fix: has_fix, fix_span: fix_sp,
			fix_replacement: fix_rep, fix_kind: fkind, fix_literal: fix_lit,
			fix_atomic: fix_atom, late: late
		))
	}

	name_spans := get_span_map(data, r, file_id)
	let_head_spans := get_span_map(data, r, file_id)
	bench_decls := get_u32_list(data, r)
	bench_per := get_u32_list(data, r)
	tparam_decls := get_u32_list(data, r)
	tparam_starts := get_u32_list(data, r)
	tparam_counts := get_u32_list(data, r)
	tparam_names := get_u32_list(data, r)
	tparam_bound_counts := get_u32_list(data, r)
	tparam_bounds := get_u32_list(data, r)
	tparam_defaults := get_u32_list(data, r)
	opaque_decls := get_u32_list(data, r)
	exported_aliases := get_u32_list(data, r)
	extern_decls := get_u32_list(data, r)
	packed_decls := get_u32_list(data, r)
	union_decls := get_u32_list(data, r)
	variadic_decls := get_u32_list(data, r)
	link_decls := get_u32_list(data, r)
	link_names := get_str_list(data, r)
	if link_decls.length() != link_names.length() { return null }

	var extern_link_names = Map[UInt32, String]()
	for i in 0..link_decls.length().to_int_wrapping() {
		extern_link_names[link_decls[i]] = link_names[i].clone()
	}

	union_types := get_u32_list(data, r)
	iface_method_decls := get_u32_list(data, r)
	iface_method_modes := get_u32_list(data, r)
	iface_method_starts := get_u32_list(data, r)
	receiver_decls := get_u32_list(data, r)
	receiver_param_counts := get_u32_list(data, r)
	receiver_arg_decls := get_u32_list(data, r)
	n_rargs := get_vu32(data, r).to_int()
	if not rem_allows(data, r, n_rargs, 1) { return null }

	var receiver_arg_nodes = List[List[UInt32]]()

	for _i in 0..n_rargs {
		grp := get_u32_list(data, r)
		if not r.ok { return null }

		receiver_arg_nodes.append(grp)
	}

	if not r.ok or r.at != data.length().to_int_wrapping() { return null }

	// Validate structural parallel-list invariants and top-level decl bounds.
	if (
		bench_decls.length() != bench_per.length()
		or tparam_decls.length() != tparam_starts.length()
		or tparam_decls.length() != tparam_counts.length()
		or tparam_names.length() != tparam_bound_counts.length()
		or tparam_names.length() != tparam_defaults.length()
		or iface_method_decls.length() != iface_method_modes.length()
		or iface_method_decls.length() != iface_method_starts.length()
		or receiver_decls.length() != receiver_param_counts.length()
		or receiver_arg_decls.length() != receiver_arg_nodes.length()
	) {
		return null
	}
	if (not diags.is_empty()) != header.has_diags { return null }

	for d in decls {
		if d.to_int() >= nc { return null }
	}
	return Ast(
		tags: tags, a: a, b: b, extra: extra, spans: spans, ints: ints,
		strings: strings, decls: decls, diags: diags, name_spans: name_spans,
		let_head_spans: let_head_spans, bench_decls: bench_decls, bench_per: bench_per,
		tparam_decls: tparam_decls, tparam_starts: tparam_starts,
		tparam_counts: tparam_counts, tparam_names: tparam_names,
		tparam_bound_counts: tparam_bound_counts, tparam_bounds: tparam_bounds,
		tparam_defaults: tparam_defaults, opaque_decls: opaque_decls,
		exported_aliases: exported_aliases, extern_decls: extern_decls,
		packed_decls: packed_decls, union_decls: union_decls,
		variadic_decls: variadic_decls, extern_link_names: extern_link_names,
		union_types: union_types, iface_method_decls: iface_method_decls,
		iface_method_modes: iface_method_modes,
		iface_method_starts: iface_method_starts, receiver_decls: receiver_decls,
		receiver_param_counts: receiver_param_counts,
		receiver_arg_decls: receiver_arg_decls, receiver_arg_nodes: receiver_arg_nodes
	)
}

// Verifies and decodes both the `.msmod` v4 header and `Ast` in a single SHA-256 pass.
export fn decode_ast_with_header(raw &Bytes, file_id UInt32) DecodedAst? {
	header := decode_ast_header(raw)
	if header == null { return null }

	ast := decode_ast_verified(raw, file_id, header)
	if ast == null { return null }

	return DecodedAst(header: header, ast: ast)
}

// Decodes a binary `.msmod` payload into an `Ast` stamped with `file_id`, or returns
// `null` if the payload is truncated, checksum-mismatched, version-mismatched, or
// structurally invalid.
export fn decode_ast(raw &Bytes, file_id UInt32) Ast? {
	decoded := decode_ast_with_header(raw, file_id)
	if decoded == null { return null }

	return decoded.ast
}
