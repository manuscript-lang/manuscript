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
	layout_of from "./shape.ms",
	MIR_TY_BOOL,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_MAP_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MOP_MAP_CONTAINS,
	MOP_MAP_GET,
	MOP_MAP_UPDATE,
	MirModule from "@mir/mir.ms",
)

// Where an entry's value sits and how wide an entry is, for an `Int` key and a value of
// `size` bytes aligned to `align`.
type Slot {
	value_at, stride Int
}

fn slot_of(size, align Int) Slot {
	value_at := (16 + align - 1) / align * align
	stride_align := if align > 8 { align } else { 8 }
	stride := (value_at + size + stride_align - 1) / stride_align * stride_align
	return Slot(value_at, stride)
}

// Whether `ty` is a one-word-or-smaller number or flag: a value the runtime copies
// bitwise.
export fn is_plain_scalar(ty UInt32) Bool {
	return (
		ty == MIR_TY_BOOL
		or ty == MIR_TY_INT
		or ty == MIR_TY_INT8
		or ty == MIR_TY_INT16
		or ty == MIR_TY_INT32
		or ty == MIR_TY_UINT8
		or ty == MIR_TY_UINT16
		or ty == MIR_TY_UINT32
		or ty == MIR_TY_UINT64
		or ty == MIR_TY_FLOAT32
		or ty == MIR_TY_FLOAT64
	)
}

// The probe for map type `ty` (a map, not a set, keyed by `Int`), or "" when there is
// none.
export fn probe_sym(module MirModule, ty UInt32) String {
	if ty < MIR_TY_MAP_BASE or ty >= MIR_TY_SET_BASE { return "" }

	mi := (ty - MIR_TY_MAP_BASE).to_int()
	if module.map_keys[mi] != MIR_TY_INT { return "" }

	vl := layout_of(module, module.map_vals[mi])
	if vl.align > 8 or vl.align < 1 { return "" }

	s := slot_of(vl.size, vl.align)
	return f"@.probe_int.{s.stride}.{s.value_at}"
}

// The definition of the probe `sym` names (see `probe_sym`).
export fn probe_define(sym String) List[String] {
	parts := sym.split(".")
	stride := parts[2]
	value_at := parts[3]
	return [
		f"define internal ptr {sym}(ptr %m, i64 %k) alwaysinline nounwind memory(read) \{",
		"entry:", "  %lenp = getelementptr i8, ptr %m, i64 16",
		"  %len = load i64, ptr %lenp", "  %empty = icmp eq i64 %len, 0",
		"  br i1 %empty, label %miss, label %go", "go:",
		"  %x = xor i64 %k, -7046029254386353131",
		"  %lo = mul i64 %x, -49064778989728563", "  %xw = zext i64 %x to i128",
		"  %wide = mul i128 %xw, 18397679294719823053", "  %hiw = lshr i128 %wide, 64",
		"  %hi = trunc i128 %hiw to i64", "  %mixed = xor i64 %lo, %hi",
		"  %h = or i64 %mixed, -9223372036854775808",
		"  %slotsp = getelementptr i8, ptr %m, i64 0",
		"  %slots = load ptr, ptr %slotsp",
		"  %indexp = getelementptr i8, ptr %m, i64 8",
		"  %index = load ptr, ptr %indexp",
		"  %maskp = getelementptr i8, ptr %m, i64 40", "  %mask = load i64, ptr %maskp",
		"  %top = lshr i64 %h, 32", "  %folded = xor i64 %h, %top",
		"  %start = and i64 %folded, %mask", "  br label %loop", "loop:",
		"  %pos = phi i64 [ %start, %go ], [ %next, %step ]",
		"  %wordp = getelementptr i64, ptr %index, i64 %pos",
		"  %word = load i64, ptr %wordp", "  %free = icmp eq i64 %word, 0",
		"  br i1 %free, label %miss, label %tagged", "tagged:",
		"  %diff = xor i64 %word, %h", "  %tag = lshr i64 %diff, 32",
		"  %same = icmp eq i64 %tag, 0", "  br i1 %same, label %check, label %step",
		"check:", "  %low = and i64 %word, 4294967295", "  %number = sub i64 %low, 1",
		f"  %offset = mul i64 %number, {stride}",
		"  %slot = getelementptr i8, ptr %slots, i64 %offset",
		"  %keyp = getelementptr i8, ptr %slot, i64 8",
		"  %stored = load i64, ptr %keyp", "  %found = icmp eq i64 %stored, %k",
		"  br i1 %found, label %hit, label %step", "step:", "  %more = add i64 %pos, 1",
		"  %next = and i64 %more, %mask", "  br label %loop", "hit:",
		f"  %value = getelementptr i8, ptr %slot, i64 {value_at}", "  ret ptr %value",
		"miss:", "  ret ptr null", "}"
	]
}

// The definitions of every probe the module's lookups call.
export fn probe_definitions(module MirModule) List[String] {
	var seen = Map[String, Bool]()
	var out = List[String]()

	for f in module.funcs {
		for i in 0..f.ops.length() {
			op := f.ops[i]
			if op != MOP_MAP_GET and op != MOP_MAP_CONTAINS and op != MOP_MAP_UPDATE { continue }

			sym := probe_sym(module, f.tys[f.a[i].to_int()])
			if sym.is_empty() or seen.contains(sym) { continue }

			seen[sym.clone()] = true
			out.extend(probe_define(sym))
		}
	}

	return out
}
