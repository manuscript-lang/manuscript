// Inline map probes: a lookup in a `Map[Int, V]` runs as a short loop in the caller,
// not as a call into the runtime. The map's memory form and the hash are the runtime's
// (src/base/map.h, src/base/hash.h): seven words (slots, index, length, used, capacity,
// mask, descriptor); an index word holds the hash's high 32 bits and the entry number
// plus one; an entry holds the hash word, the key and the value, laid out as
// `ms_map_layout_of` does.
//
// One `alwaysinline` function per slot shape is defined in the module, so the loop is
// optimised together with the key computation and the use of the value. It answers the
// address of the value, or null when the key is absent, and reads nothing but the map.
import (
	map_or_set_idx from "./shape.ms",
	MIR_TY_BOOL,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_MAP_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_STRING,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MOP_MAP_CONTAINS,
	MOP_MAP_ELEM_ADDR,
	MOP_MAP_GET,
	MOP_MAP_UPDATE,
	MirModule from "@mir/mir.ms",
	layout_of from "@mir/shape_image.ms",
)

// Where an entry's value sits and how wide an entry is, for an `Int` key and a value of
// `size` bytes aligned to `align`.
type Slot {
	value_at, stride Int
}

fn slot_of(key_size, size, align Int) Slot {
	value_at := (8 + key_size + align - 1) / align * align
	stride_align := if align > 8 { align } else { 8 }
	stride := (value_at + size + stride_align - 1) / stride_align * stride_align
	return Slot(value_at, stride)
}

// Whether `ty` is a one-word-or-smaller number or flag: a value the runtime copies
// bitwise.
export fn is_plain_scalar(ty UInt32) Bool {
	return (
		ty == MIR_TY_BOOL or ty == MIR_TY_INT or ty == MIR_TY_INT8 or ty == MIR_TY_INT16
		or ty == MIR_TY_INT32 or ty == MIR_TY_UINT8 or ty == MIR_TY_UINT16
		or ty == MIR_TY_UINT32 or ty == MIR_TY_UINT64 or ty == MIR_TY_FLOAT32
		or ty == MIR_TY_FLOAT64
	)
}

// The probe for map or set type `ty` (keyed by `Int` or `String`), or "" when there is
// none. A set holds a `Bool` per member, as a map does.
export fn probe_sym(module &MirModule, ty UInt32) String {
	if ty < MIR_TY_MAP_BASE or ty >= MIR_TY_PROMISE_BASE { return "" }

	mi := map_or_set_idx(ty)
	kt := module.map_keys[mi]
	if kt != MIR_TY_INT and kt != MIR_TY_STRING { return "" }

	vl := layout_of(module, module.map_vals[mi])
	if vl.align > 8 or vl.align < 1 { return "" }

	key_size := if kt == MIR_TY_INT { 8 } else { 16 }
	s := slot_of(key_size, vl.size, vl.align)
	kind := if kt == MIR_TY_INT { "int" } else { "str" }
	return f"@.probe_{kind}.{s.stride}.{s.value_at}"
}

// The definition of the probe `sym` names (see `probe_sym`).
export fn probe_define(sym &String) List[String] {
	if sym.starts_with("@.probe_str.") { return probe_str_define(sym) }

	parts := sym.split(".")
	stride := parts[2]
	value_at := parts[3]
	return [
		f"define internal ptr {sym}(ptr %m, ptr %key) alwaysinline nounwind memory(read) \{",
		"entry:",
		"  %lenp = getelementptr i8, ptr %m, i64 16",
		"  %len = load i64, ptr %lenp",
		"  %empty = icmp eq i64 %len, 0",
		"  br i1 %empty, label %miss, label %go",
		"go:",
		"  %k = load i64, ptr %key",
		"  %x = xor i64 %k, -7046029254386353131",
		"  %lo = mul i64 %x, -49064778989728563",
		"  %xw = zext i64 %x to i128",
		"  %wide = mul i128 %xw, 18397679294719823053",
		"  %hiw = lshr i128 %wide, 64",
		"  %hi = trunc i128 %hiw to i64",
		"  %mixed = xor i64 %lo, %hi",
		"  %h = or i64 %mixed, -9223372036854775808",
		"  %slotsp = getelementptr i8, ptr %m, i64 0",
		"  %slots = load ptr, ptr %slotsp",
		"  %indexp = getelementptr i8, ptr %m, i64 8",
		"  %index = load ptr, ptr %indexp",
		"  %maskp = getelementptr i8, ptr %m, i64 40",
		"  %mask = load i64, ptr %maskp",
		"  %top = lshr i64 %h, 32",
		"  %folded = xor i64 %h, %top",
		"  %start = and i64 %folded, %mask",
		"  br label %loop",
		"loop:",
		"  %pos = phi i64 [ %start, %go ], [ %next, %step ]",
		"  %wordp = getelementptr i64, ptr %index, i64 %pos",
		"  %word = load i64, ptr %wordp",
		"  %free = icmp eq i64 %word, 0",
		"  br i1 %free, label %miss, label %tagged",
		"tagged:",
		"  %diff = xor i64 %word, %h",
		"  %tag = lshr i64 %diff, 32",
		"  %same = icmp eq i64 %tag, 0",
		"  br i1 %same, label %check, label %step",
		"check:",
		"  %low = and i64 %word, 4294967295",
		"  %number = sub i64 %low, 1",
		f"  %offset = mul i64 %number, {stride}",
		"  %slot = getelementptr i8, ptr %slots, i64 %offset",
		"  %keyp = getelementptr i8, ptr %slot, i64 8",
		"  %stored = load i64, ptr %keyp",
		"  %found = icmp eq i64 %stored, %k",
		"  br i1 %found, label %hit, label %step",
		"step:",
		"  %more = add i64 %pos, 1",
		"  %next = and i64 %more, %mask",
		"  br label %loop",
		"hit:",
		f"  %value = getelementptr i8, ptr %slot, i64 {value_at}",
		"  ret ptr %value",
		"miss:",
		"  ret ptr null",
		"}",
	]
}

// The key's words for the `String` probe, and the hash of the string they spell
// (`ms_hash_span` in src/base/hash.h): a string of fifteen bytes or fewer is stored in
// its two words and hashed from them; a longer one is folded eight bytes at a time; the
// rare short text kept outside its words is hashed by the runtime.
fn fold(dst, a, k &String) List[String] {
	return [
		f"  %{dst}.xa = zext i64 {a} to i128", f"  %{dst}.p = mul i128 %{dst}.xa, {k}",
		f"  %{dst}.l = trunc i128 %{dst}.p to i64",
		f"  %{dst}.s = lshr i128 %{dst}.p, 64",
		f"  %{dst}.h = trunc i128 %{dst}.s to i64",
		f"  %{dst} = xor i64 %{dst}.l, %{dst}.h"
	]
}

fn string_hash_ir() List[String] {
	k1 := "18397679294719823053"
	k0 := "11400714819323198485"
	var out = [
		"go:", "  %w0 = load i64, ptr %key",
		"  %w1p = getelementptr i8, ptr %key, i64 8", "  %w1 = load i64, ptr %w1p",
		"  %tag0 = lshr i64 %w1, 62", "  %inline = icmp eq i64 %tag0, 1",
		"  br i1 %inline, label %short, label %notshort", "short:",
		"  %n0 = lshr i64 %w1, 56", "  %n = and i64 %n0, 15",
		"  %high = and i64 %w1, 72057594037927935",
		"  %s0m = mul i64 %n, -49064778989728563",
		"  %s0 = xor i64 %s0m, -7046029254386353131", "  %s0x = xor i64 %s0, %w0"
	]
	out.extend(fold("h1", "%s0x", k1))
	out.append("  %h1x = xor i64 %h1, %high")
	out.extend(fold("hs", "%h1x", k0))
	out.extend(
		[
			"  br label %hashed", "notshort:", "  %size = and i64 %w1, 2147483647",
			"  %longer = icmp uge i64 %size, 16",
			"  br i1 %longer, label %longh, label %callh", "callh:",
			"  %hc = call i64 @msrt_string_hash(ptr %key)", "  br label %hashed",
			"longh:", "  %data = load ptr, ptr %key",
			"  %h0m = mul i64 %size, -49064778989728563",
			"  %h0 = xor i64 %h0m, -7046029254386353131", "  br label %foldloop",
			"foldloop:", "  %fi = phi i64 [ 0, %longh ], [ %fend, %foldbody ]",
			"  %acc = phi i64 [ %h0, %longh ], [ %acc2, %foldbody ]",
			"  %fend = add i64 %fi, 8", "  %more8 = icmp sle i64 %fend, %size",
			"  br i1 %more8, label %foldbody, label %foldtail", "foldbody:",
			"  %wp = getelementptr i8, ptr %data, i64 %fi",
			"  %fword = load i64, ptr %wp, align 1", "  %accx = xor i64 %acc, %fword"
		]
	)
	out.extend(fold("acc2", "%accx", k1))
	out.extend(
		[
			"  br label %foldloop", "foldtail:", "  %lastoff = sub i64 %size, 8",
			"  %lp = getelementptr i8, ptr %data, i64 %lastoff",
			"  %last = load i64, ptr %lp, align 1", "  %lastx = xor i64 %acc, %last"
		]
	)
	out.extend(fold("hl", "%lastx", k0))
	out.extend(
		[
			"  br label %hashed", "hashed:",
			"  %hraw = phi i64 [ %hs, %short ], [ %hc, %callh ], [ %hl, %foldtail ]",
			"  %h = or i64 %hraw, -9223372036854775808"
		]
	)
	return out
}

// Whether the string in the entry at `%slot` is the one at `%key`: equal words decide
// it; two blocks of 16 to 32 bytes compare with four overlapping words; the runtime
// compares the rest.
fn string_match_ir() List[String] {
	return [
		"check:", "  %slot = getelementptr i8, ptr %slots, i64 %offset",
		"  %storedh = load i64, ptr %slot", "  %samehash = icmp eq i64 %storedh, %h",
		"  br i1 %samehash, label %words, label %step", "words:",
		"  %sk0p = getelementptr i8, ptr %slot, i64 8", "  %sk0 = load i64, ptr %sk0p",
		"  %sk1p = getelementptr i8, ptr %slot, i64 16", "  %sk1 = load i64, ptr %sk1p",
		"  %e0 = icmp eq i64 %sk0, %w0", "  %e1 = icmp eq i64 %sk1, %w1",
		"  %ew = and i1 %e0, %e1", "  br i1 %ew, label %hit, label %compare",
		"compare:", "  %sn = and i64 %sk1, 2147483647",
		"  %kn = and i64 %w1, 2147483647", "  %stag = lshr i64 %sk1, 62",
		"  %sout = icmp ne i64 %stag, 1", "  %kout = icmp ne i64 %tag0, 1",
		"  %bothout = and i1 %sout, %kout", "  %samelen = icmp eq i64 %sn, %kn",
		"  %ge16 = icmp uge i64 %sn, 16", "  %le32 = icmp ule i64 %sn, 32",
		"  %w_a = and i1 %bothout, %samelen", "  %w_b = and i1 %ge16, %le32",
		"  %blocks = and i1 %w_a, %w_b",
		"  br i1 %blocks, label %blockcmp, label %general", "blockcmp:",
		"  %sp = load ptr, ptr %sk0p", "  %kp = load ptr, ptr %key",
		"  %o2 = sub i64 %sn, 16", "  %o3 = sub i64 %sn, 8",
		"  %sp8 = getelementptr i8, ptr %sp, i64 8",
		"  %kp8 = getelementptr i8, ptr %kp, i64 8",
		"  %sp2 = getelementptr i8, ptr %sp, i64 %o2",
		"  %kp2 = getelementptr i8, ptr %kp, i64 %o2",
		"  %sp3 = getelementptr i8, ptr %sp, i64 %o3",
		"  %kp3 = getelementptr i8, ptr %kp, i64 %o3",
		"  %sv0 = load i64, ptr %sp, align 1", "  %kv0 = load i64, ptr %kp, align 1",
		"  %sv1 = load i64, ptr %sp8, align 1", "  %kv1 = load i64, ptr %kp8, align 1",
		"  %sv2 = load i64, ptr %sp2, align 1", "  %kv2 = load i64, ptr %kp2, align 1",
		"  %sv3 = load i64, ptr %sp3, align 1", "  %kv3 = load i64, ptr %kp3, align 1",
		"  %q0 = icmp eq i64 %sv0, %kv0", "  %q1 = icmp eq i64 %sv1, %kv1",
		"  %q2 = icmp eq i64 %sv2, %kv2", "  %q3 = icmp eq i64 %sv3, %kv3",
		"  %q01 = and i1 %q0, %q1", "  %q23 = and i1 %q2, %q3",
		"  %qall = and i1 %q01, %q23", "  br i1 %qall, label %hit, label %step",
		"general:", "  %eqb = call i8 @msrt_string_eq(ptr %sk0p, ptr %key)",
		"  %eqs = icmp ne i8 %eqb, 0", "  br i1 %eqs, label %hit, label %step"
	]
}

fn probe_str_define(sym &String) List[String] {
	parts := sym.split(".")
	stride := parts[2]
	value_at := parts[3]
	var out = [
		f"define internal ptr {sym}(ptr %m, ptr %key) alwaysinline nounwind \{",
		"entry:", "  %lenp = getelementptr i8, ptr %m, i64 16",
		"  %len = load i64, ptr %lenp", "  %empty = icmp eq i64 %len, 0",
		"  br i1 %empty, label %miss, label %go"
	]
	out.extend(string_hash_ir())
	out.extend(
		[
			"  %slots = load ptr, ptr %m",
			"  %indexp = getelementptr i8, ptr %m, i64 8",
			"  %index = load ptr, ptr %indexp",
			"  %maskp = getelementptr i8, ptr %m, i64 40",
			"  %mask = load i64, ptr %maskp", "  %top = lshr i64 %h, 32",
			"  %folded = xor i64 %h, %top", "  %start = and i64 %folded, %mask",
			"  br label %loop", "loop:",
			"  %pos = phi i64 [ %start, %hashed ], [ %next, %step ]",
			"  %wordp = getelementptr i64, ptr %index, i64 %pos",
			"  %word = load i64, ptr %wordp", "  %free = icmp eq i64 %word, 0",
			"  br i1 %free, label %miss, label %tagged", "tagged:",
			"  %diff = xor i64 %word, %h", "  %tag = lshr i64 %diff, 32",
			"  %same = icmp eq i64 %tag, 0",
			"  br i1 %same, label %entry_at, label %step", "entry_at:",
			"  %low = and i64 %word, 4294967295", "  %number = sub i64 %low, 1",
			f"  %offset = mul i64 %number, {stride}", "  br label %check"
		]
	)
	out.extend(string_match_ir())
	out.extend(
		[
			"step:", "  %more = add i64 %pos, 1", "  %next = and i64 %more, %mask",
			"  br label %loop", "hit:",
			f"  %value = getelementptr i8, ptr %slot, i64 {value_at}",
			"  ret ptr %value", "miss:", "  ret ptr null", "}"
		]
	)
	return out
}

// The definitions of every probe called by the functions at `func_indices`, sorted by
// probe symbol name for deterministic CGU output.
export fn probe_definitions_for(
	module &MirModule, func_indices &List[Int]
) List[String] {
	var seen = Set[String]()

	for fi in func_indices {
		f := module.funcs[fi]

		for i in 0..f.ops.length().to_int_wrapping() {
			op := f.ops[i]
			if (
				op != MOP_MAP_GET and op != MOP_MAP_CONTAINS and op != MOP_MAP_UPDATE
				and op != MOP_MAP_ELEM_ADDR
			) {
				continue
			}

			sym := probe_sym(module, f.tys[f.a[i].to_int()])
			if not sym.is_empty() { seen.add(sym) }
		}
	}

	var syms = seen.values()
	syms.sort((a, b) => a.compare(b))

	var out = List[String]()
	for sym in syms {
		out.extend(probe_define(sym))
	}
	return out
}

// The definitions of every probe the module's lookups call.
export fn probe_definitions(module &MirModule) List[String] => (probe_definitions_for(
	module, (0..module.funcs.length().to_int_wrapping()).map(i => i)
))
