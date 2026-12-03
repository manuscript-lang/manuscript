// Shape tables (src/abi/shape.h) for the types that reach a native reading a value by
// shape (`msstd_json_decode`, `msstd_json_stringify`). The image describes the layout
// this emitter gives the type in LLVM, so the runtime reads and builds ms1 values in
// place. See design/proposals/self-host-shape-tables.md.
import (
	MIR_TY_BOOL,
	MIR_TY_BYTES,
	MIR_TY_ENUM_BASE,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_FN_BASE,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MirEnum,
	MirModule,
	is_boxed_opt,
	mir_result_err,
	mir_result_ok
) from "@mir/mir.ms"

SK_VOID Int := 0
SK_BOOL Int := 1
SK_INT Int := 2
SK_UINT Int := 3
SK_FLOAT Int := 4
SK_STRING Int := 5
SK_BYTES Int := 6
SK_LIST Int := 7
SK_MAP Int := 8
SK_SET Int := 9
SK_OPTIONAL Int := 10
SK_RECORD Int := 11
SK_ALTERNATIVE Int := 12
SK_OPAQUE Int := 15
SK_FUNCTION Int := 16
SHAPE_NONE Int := 4294967295
SHAPE_MAGIC Int := 1213486925

export fn map_or_set_idx(ty UInt32) Int {
	if ty >= MIR_TY_SET_BASE and ty < MIR_TY_PROMISE_BASE {
		return (ty - MIR_TY_SET_BASE).to_int()
	}
	return (ty - MIR_TY_MAP_BASE).to_int()
}

export fn type_desc_sym(ty UInt32) String {
	if ty == MIR_TY_STRING { return "@msrt_desc_string" }
	if ty == MIR_TY_BYTES { return "@msrt_desc_bytes" }
	if ty == MIR_TY_BOOL { return "@msrt_desc_bool" }
	if ty == MIR_TY_FLOAT64 { return "@msrt_desc_float" }
	if ty == MIR_TY_FLOAT32 { return "@msrt_desc_float32" }
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return "@.desc_i8" }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return "@.desc_i16" }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return "@.desc_i32" }
	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		return f"@.desc_map.{map_or_set_idx(ty)}"
	}
	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		return f"@.desc_list.{ty - MIR_TY_LIST_BASE}"
	}
	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		return f"@.desc_enum.{ty - MIR_TY_ENUM_BASE}"
	}
	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		return f"@.desc_struct.{ty - MIR_TY_STRUCT_BASE}"
	}
	if ty == MIR_TY_INT or ty == MIR_TY_UINT64 { return "@msrt_desc_int" }

	// Every other type (function, nullable, result, promise, void) is described by a
	// constant `emit_type_descs` defines from its layout.
	return f"@.desc_t.{ty}"
}

// The untyped JSON value: an alternative named `JsonValue` of six cases, `Null` and
// five with one payload (Bool, String, String, List, Map). The runtime builds it
// through a constructor thunk instead of reading its shape.
export fn is_json_tree(module MirModule, ty UInt32) Bool {
	if ty < MIR_TY_ENUM_BASE or ty >= MIR_TY_LIST_BASE { return false }

	en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
	if not en.name.ends_with(
		"JsonValue"
	) or en.case_names.length() != 6 { return false }
	if en.flat_field_types.length() != 5 { return false }

	for c in 0..6 {
		if en.case_flat_offsets[c].to_int() != (if c == 0 { 0 } else { c - 1 }) {
			return false
		}
	}
	return true
}

// `@.json_tree_ctor.N`: moves the payload the runtime parsed into the case `kind` of the
// value at `out`.
fn tree_ctor_ir(module MirModule, ty UInt32, var lines List[String]) Void {
	en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
	ety := f"%enum.{en.name}"
	lines.append(
		f"define internal i64 @.json_tree_ctor.{ty}(i64 %kind, ptr %payload, ptr %out) \{"
	)

	targets := (0..6).map(c => f"i64 {c}, label %c{c}")
	lines.append(f"  switch i64 %kind, label %c0 [{targets.join(" ")}]")

	for c in 0..6 {
		lines.append(f"c{c}:")

		if c == 0 {
			lines.append(f"  %e{c} = insertvalue {ety} zeroinitializer, i64 0, 0")
		} else {
			fty := en.flat_field_types[c - 1]

			if fty == MIR_TY_BOOL {
				lines.append(f"  %b{c} = load i8, ptr %payload")
				lines.append(f"  %v{c} = icmp ne i8 %b{c}, 0")
				lines.append(f"  %t{c} = insertvalue {ety} zeroinitializer, i64 {c}, 0")
				lines.append(f"  %e{c} = insertvalue {ety} %t{c}, i1 %v{c}, {c}")
			} else {
				lty := if fty == MIR_TY_STRING {
					"%MsString"
				} else if fty >= MIR_TY_MAP_BASE {
					"%MsMap"
				} else {
					"%MsList"
				}
				lines.append(f"  %v{c} = load {lty}, ptr %payload")
				lines.append(f"  %t{c} = insertvalue {ety} zeroinitializer, i64 {c}, 0")
				lines.append(f"  %e{c} = insertvalue {ety} %t{c}, {lty} %v{c}, {c}")
			}
		}

		lines.append(f"  store {ety} %e{c}, ptr %out")
		lines.append("  ret i64 0")
	}

	lines.append("}")
}

export fn llvm_ty(module MirModule, ty UInt32) String {
	if ty >= MIR_TY_RESULT_BASE {
		ok_id := mir_result_ok(module, ty)
		err_id := mir_result_err(module, ty)
		ok_t := if ok_id == MIR_TY_VOID { "i8" } else { llvm_ty(module, ok_id) }
		err_t := if err_id == MIR_TY_VOID {
			"i8"
		} else if err_id == 0 {
			"%MsString"
		} else {
			llvm_ty(module, err_id)
		}
		return f"\{ i1, {ok_t}, {err_t} \}"
	}

	if is_boxed_opt(module, ty) { return "ptr" }
	if ty >= MIR_TY_NULLABLE_BASE {
		return f"\{ i1, {llvm_ty(module, ty - MIR_TY_NULLABLE_BASE)} \}"
	}
	if ty >= MIR_TY_FN_BASE { return "{ ptr, ptr }" }

	if ty >= MIR_TY_PROMISE_BASE {
		inner := module.promise_inners[(ty - MIR_TY_PROMISE_BASE).to_int()]
		ok_t := if inner == MIR_TY_VOID { "i8" } else { llvm_ty(module, inner) }
		err_t := if module.error_struct_ty != 0 {
			llvm_ty(module, module.error_struct_ty)
		} else {
			"%MsString"
		}
		return f"\{ i1, {ok_t}, {err_t} \}"
	}

	if ty >= MIR_TY_MAP_BASE { return "%MsMap" }
	if ty >= MIR_TY_LIST_BASE { return "%MsList" }

	if ty >= MIR_TY_ENUM_BASE {
		en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
		return if en.boxed { "ptr" } else { f"%enum.{en.name}" }
	}

	if ty == MIR_TY_VOID { return "void" }
	if ty == MIR_TY_BOOL { return "i1" }
	if ty == MIR_TY_STRING or ty == 15 { return "%MsString" }
	if ty == MIR_TY_BYTES { return "%MsList" }
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return "i8" }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return "i16" }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return "i32" }
	if ty == MIR_TY_FLOAT32 { return "float" }
	if ty == MIR_TY_FLOAT64 { return "double" }

	if ty >= MIR_TY_STRUCT_BASE {
		st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
		if st.is_iface { return "{ ptr, ptr }" }

		return f"%struct.{st.name}"
	}

	return "i64"
}

export type Layout {
	size, align Int
}

fn align_up(n, a Int) Int => (n + a - 1) / a * a

// The offsets of consecutive `tys` laid out from `start`, then the whole size and
// alignment, as LLVM lays out `{ tys... }` after `start` bytes of header.
fn place(module MirModule, tys List[UInt32], start, start_align Int) Layout {
	var at = start
	var align = start_align

	for ty in tys {
		l := layout_of(module, ty)
		at = align_up(at, l.align) + l.size
		if l.align > align { align = l.align }
	}

	return Layout(align_up(at, align), align)
}

fn offsets_of(module MirModule, tys List[UInt32], start Int) List[Int] {
	var at = start
	var out = List[Int]()

	for ty in tys {
		l := layout_of(module, ty)
		at = align_up(at, l.align)
		out.append(at)
		at += l.size
	}

	return out
}

fn slot_ty(ty UInt32) UInt32 => if ty == MIR_TY_VOID { MIR_TY_UINT8 } else { ty }

// The tag and every case's fields, as `%enum.T` lays them out: the value of an inline
// enum, and the heap block a boxed enum points to.
export fn enum_block_layout(module MirModule, en MirEnum) Layout {
	if not en.boxed {
		return place(module, en.flat_field_types.map(t => slot_ty(t)), 8, 8)
	}

	var size = 8

	for ci in 0..en.case_names.length() {
		cs := boxed_case_size(module, en, ci)
		if cs > size { size = cs }
	}

	return Layout(size, 8)
}

fn case_stop(en MirEnum, ci Int) Int {
	if ci + 1 < en.case_flat_offsets.length() {
		return en.case_flat_offsets[ci + 1].to_int()
	}
	return en.flat_field_types.length()
}

fn case_field_types(en MirEnum, ci Int) List[UInt32] {
	return (en.case_flat_offsets[ci].to_int()..case_stop(en, ci)).map(
		fi => slot_ty(en.flat_field_types[fi])
	)
}

// A boxed enum's block holds the tag, then only the fields of the case it is, so the
// cases share the space after the tag and a block is as big as its case needs. These
// are the byte offsets of every flat field, in the case that owns it.
export fn boxed_field_offsets(module MirModule, en MirEnum) List[Int] {
	var out = List[Int]()
	for ci in 0..en.case_names.length() {
		out.extend(offsets_of(module, case_field_types(en, ci), 8))
	}
	return out
}

// The bytes of a block of case `ci` of a boxed enum.
export fn boxed_case_size(module MirModule, en MirEnum, ci Int) Int {
	return place(module, case_field_types(en, ci), 8, 8).size
}

// Whether `ty` is an enum stored as one pointer to a heap block.
export fn is_boxed_enum(module MirModule, ty UInt32) Bool {
	if ty < MIR_TY_ENUM_BASE or ty >= MIR_TY_LIST_BASE { return false }

	idx := (ty - MIR_TY_ENUM_BASE).to_int()
	return idx < module.enums.length() and module.enums[idx].boxed
}

// Size and alignment of `llvm_ty(ty)` under LLVM's default data layout.
export fn layout_of(module MirModule, ty UInt32) Layout {
	if ty >= MIR_TY_RESULT_BASE {
		ok := slot_ty(mir_result_ok(module, ty))
		err_id := mir_result_err(module, ty)
		err := if err_id == 0 { MIR_TY_STRING } else { slot_ty(err_id) }
		return place(module, [MIR_TY_BOOL, ok, err], 0, 1)
	}

	if is_boxed_opt(module, ty) { return Layout(8, 8) }
	if ty >= MIR_TY_NULLABLE_BASE {
		return place(module, [MIR_TY_BOOL, slot_ty(ty - MIR_TY_NULLABLE_BASE)], 0, 1)
	}
	if ty >= MIR_TY_FN_BASE { return Layout(16, 8) }

	if ty >= MIR_TY_PROMISE_BASE {
		inner := module.promise_inners[(ty - MIR_TY_PROMISE_BASE).to_int()]
		err := if module.error_struct_ty != 0 {
			slot_ty(module.error_struct_ty)
		} else {
			MIR_TY_STRING
		}
		return place(module, [MIR_TY_BOOL, slot_ty(inner), err], 0, 1)
	}

	if ty >= MIR_TY_MAP_BASE { return Layout(56, 8) }
	if ty >= MIR_TY_LIST_BASE { return Layout(24, 8) }

	if ty >= MIR_TY_ENUM_BASE {
		en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
		if en.boxed { return Layout(8, 8) }

		return enum_block_layout(module, en)
	}

	if ty == MIR_TY_BOOL or ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 or ty == MIR_TY_VOID {
		return Layout(1, 1)
	}
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return Layout(2, 2) }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 or ty == MIR_TY_FLOAT32 {
		return Layout(4, 4)
	}
	if ty == MIR_TY_STRING or ty == 15 { return Layout(16, 8) }
	if ty == MIR_TY_BYTES { return Layout(24, 8) }

	if ty >= MIR_TY_STRUCT_BASE {
		st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
		if st.is_iface { return Layout(16, 8) }

		return place(module, st.field_types.map(t => slot_ty(t)), 0, 1)
	}

	return Layout(8, 8)
}

type Shape {
	kind, flags, align, size, name, first, count, elem, value, extra Int
}

type Member {
	name, shape, offset, tag, first, count Int
	// A field with a default: 1, and the function that builds it (its index + 1).
	flags, thunk Int = 0
}

type ShapeBuild {
	shapes List[Shape] = []
	types List[UInt32] = []
	members List[Member] = []
	strings List[Int] = []
	names Map[String, Int] = Map[String, Int]()
	index Map[Int, Int] = Map[Int, Int]()
}

fn add_name(var b ShapeBuild, text String) Int {
	known := b.names.get(text)
	if known != null { return known }

	at := b.strings.length()
	raw := text.view_bytes()
	for i in 0..raw.length() {
		b.strings.append(raw.get(i).to_int())
	}
	b.strings.append(0)
	b.names[text.clone()] = at
	return at
}

fn plain(kind, size, align Int) Shape {
	return Shape(kind, 0, align, size, SHAPE_NONE, 0, 0, SHAPE_NONE, SHAPE_NONE, 0)
}

fn scalar_shape(ty UInt32) Shape? {
	if ty == MIR_TY_VOID { return plain(SK_VOID, 0, 1) }
	if ty == MIR_TY_BOOL { return plain(SK_BOOL, 1, 1) }
	if ty == MIR_TY_INT8 { return plain(SK_INT, 1, 1) }
	if ty == MIR_TY_INT16 { return plain(SK_INT, 2, 2) }
	if ty == MIR_TY_INT32 { return plain(SK_INT, 4, 4) }
	if ty == 3 { return plain(SK_INT, 8, 8) }
	if ty == MIR_TY_UINT8 { return plain(SK_UINT, 1, 1) }
	if ty == MIR_TY_UINT16 { return plain(SK_UINT, 2, 2) }
	if ty == MIR_TY_UINT32 { return plain(SK_UINT, 4, 4) }
	if ty == MIR_TY_UINT64 { return plain(SK_UINT, 8, 8) }
	if ty == MIR_TY_FLOAT32 { return plain(SK_FLOAT, 4, 4) }
	if ty == MIR_TY_FLOAT64 { return plain(SK_FLOAT, 8, 8) }
	if ty == MIR_TY_STRING or ty == 15 { return plain(SK_STRING, 16, 8) }
	if ty == MIR_TY_BYTES { return plain(SK_BYTES, 24, 8) }

	return null
}

fn is_scalar_kind(kind Int) Bool => kind <= SK_BYTES

// The shape number of `ty`, building it (and what it holds) on first use.
fn shape_of(module MirModule, var b ShapeBuild, ty UInt32) Int {
	known := b.index.get(ty.to_int())
	if known != null { return known }

	at := b.shapes.length()
	b.index[ty.to_int()] = at
	b.types.append(ty)
	b.shapes.append(plain(SK_OPAQUE, 8, 8))

	built := build_shape(module, b, ty)
	b.shapes[at] = built
	return at
}

fn build_shape(module MirModule, var b ShapeBuild, ty UInt32) Shape {
	simple := scalar_shape(ty)
	if simple != null { return simple }

	l := layout_of(module, ty)
	var s = plain(SK_OPAQUE, l.size, l.align)

	if ty >= MIR_TY_RESULT_BASE {
		s.name = add_name(b, "Result")
		return s
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		s.kind = SK_OPTIONAL
		s.elem = shape_of(module, b, inner)
		s.extra = align_up(1, layout_of(module, slot_ty(inner)).align)

		// A boxed optional is one pointer, null when absent, to a block holding the
		// payload.
		if is_boxed_opt(module, ty) { s.flags = 34 }
		return s
	}

	if ty >= MIR_TY_FN_BASE {
		s.kind = SK_FUNCTION
		return s
	}

	if ty >= MIR_TY_PROMISE_BASE { return s }

	if ty >= MIR_TY_MAP_BASE {
		is_set := ty >= MIR_TY_SET_BASE
		mi := if is_set {
			(ty - MIR_TY_SET_BASE).to_int()
		} else {
			(ty - MIR_TY_MAP_BASE).to_int()
		}
		s.kind = if is_set { SK_SET } else { SK_MAP }
		s.elem = shape_of(module, b, module.map_keys[mi])
		if not is_set { s.value = shape_of(module, b, module.map_vals[mi]) }
		return s
	}

	if ty >= MIR_TY_LIST_BASE {
		s.kind = SK_LIST
		s.elem = shape_of(
			module,
			b,
			module.list_elems[(ty - MIR_TY_LIST_BASE).to_int()],
		)
		return s
	}

	if ty >= MIR_TY_ENUM_BASE { return alternative_shape(module, b, ty, s) }
	if ty >= MIR_TY_STRUCT_BASE { return record_shape(module, b, ty, s) }

	return s
}

fn record_shape(module MirModule, var b ShapeBuild, ty UInt32, base Shape) Shape {
	var s = base.clone()
	st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()].clone()
	s.name = add_name(b, st.name)
	if st.is_iface { return s }

	s.kind = SK_RECORD

	offs := offsets_of(module, st.field_types.map(t => slot_ty(t)), 0)
	var kids = List[Int]()
	var names = List[Int]()

	for i in 0..st.field_types.length() {
		kids.append(shape_of(module, b, st.field_types[i]))

		fname := if i < st.field_names.length() { st.field_names[i].clone() } else { f"_{i}" }
		names.append(add_name(b, fname))
	}

	s.first = b.members.length()
	s.count = st.field_types.length()

	for i in 0..st.field_types.length() {
		thunk := if i < st.field_default_funcs.length() {
			st.field_default_funcs[i].to_int()
		} else {
			0
		}
		b.members.append(
			Member(
				names[i],
				kids[i],
				offs[i],
				0,
				0,
				0,
				if thunk != 0 { 1 } else { 0 },
				thunk,
			)
		)
	}

	return s
}

fn alternative_shape(module MirModule, var b ShapeBuild, ty UInt32, base Shape) Shape {
	var s = base.clone()
	en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()].clone()
	s.kind = SK_ALTERNATIVE
	if is_json_tree(module, ty) { s.flags = 16 }

	if en.boxed {
		// The slot holds a pointer to a block laid out as the inline value would be.
		s.flags = 1
		s.value = enum_block_layout(module, en).size
	}

	s.name = add_name(b, en.name)

	offs := if en.boxed {
		boxed_field_offsets(module, en)
	} else {
		offsets_of(module, en.flat_field_types.map(t => slot_ty(t)), 8)
	}
	ncases := en.case_names.length()
	var kids = List[Int]()
	var fnames = List[Int]()

	for i in 0..en.flat_field_types.length() {
		kids.append(shape_of(module, b, en.flat_field_types[i]))

		fname := if i < en.flat_field_names.length() { en.flat_field_names[i].clone() } else { f"_{i}" }
		fnames.append(add_name(b, fname))
	}

	var cnames = en.case_names.map(c => 0)
	for c in 0..en.case_names.length() {
		cnames[c] = add_name(b, en.case_names[c])
	}
	s.first = b.members.length()
	s.count = ncases

	var payload_at = s.first + ncases
	var cases = List[Member]()
	var payload = List[Member]()

	for c in 0..ncases {
		start := en.case_flat_offsets[c].to_int()
		stop := if c + 1 < ncases {
			en.case_flat_offsets[c + 1].to_int()
		} else {
			en.flat_field_types.length()
		}
		cases.append(Member(cnames[c], SHAPE_NONE, 0, c, payload_at, stop - start))
		for i in start..stop {
			payload.append(Member(fnames[i], kids[i], offs[i], 0, 0, 0))
		}
		payload_at += stop - start
	}

	b.members.extend(cases)
	b.members.extend(payload)
	return s
}

fn put32(var out List[Int], v Int) Void {
	var rest = v

	for _i in 0..4 {
		out.append(rest % 256)
		rest /= 256
	}
}

fn image_bytes(b ShapeBuild, root Int) List[Int] {
	shapes_at := 32
	members_at := shapes_at + b.shapes.length() * 32
	strings_at := members_at + b.members.length() * 32
	var out = List[Int]()
	put32(out, SHAPE_MAGIC)
	put32(out, shapes_at)
	put32(out, b.shapes.length())
	put32(out, members_at)
	put32(out, b.members.length())
	put32(out, strings_at)
	put32(out, b.strings.length())
	put32(out, root)

	for s in b.shapes {
		out.append(s.kind)
		out.append(s.flags)
		out.append(s.align % 256)
		out.append(s.align / 256)
		put32(out, s.size)
		put32(out, s.name)
		put32(out, s.first)
		put32(out, s.count)
		put32(out, s.elem)
		put32(out, s.value)
		put32(out, s.extra)
	}

	for m in b.members {
		put32(out, m.name)
		put32(out, m.shape)
		put32(out, m.offset)
		put32(out, m.tag)
		put32(out, m.first)
		put32(out, m.count)
		put32(out, m.flags)
		put32(out, 0)
	}

	out.extend(b.strings)
	return out
}

fn bytes_literal(bytes List[Int]) String {
	digits := "0123456789ABCDEF"
	parts := bytes.map(
		v => f"\\{digits.slice(v / 16, v / 16 + 1)}{digits.slice(v % 16, v % 16 + 1)}"
	)
	return parts.join("")
}

// The descriptor symbol of a shape that needs one (a collection, or a non-scalar a
// collection, record or alternative holds), `desc_sym` for the types that have one.
fn wants_descriptor(b ShapeBuild, at Int) Bool {
	for s in b.shapes {
		if s.kind == SK_LIST or s.kind == SK_SET or s.kind == SK_MAP {
			if s.elem == at or s.value == at { return true }
		}
		if s.kind == SK_RECORD or s.kind == SK_ALTERNATIVE {
			for k in 0..s.count {
				if b.members[s.first + k].shape == at { return true }
			}
		}
		if s.kind == SK_OPTIONAL and s.elem == at { return true }
	}

	s := b.shapes[at]
	if s.flags == 16 { return true }

	return s.kind == SK_LIST or s.kind == SK_SET or s.kind == SK_MAP
}

// The module-level IR of the shape table `@.shape.{ty}`: the image, the descriptor
// hooks, and the table. `opts` collects
// nullable descriptors (`@.desc_opt.N`) that the caller emits once.
export fn shape_table_ir(
	module MirModule,
	ty UInt32,
	var opts Map[UInt32, Layout],
	var ctors Map[UInt32, Bool],
	var lines List[String],
) Void {
	var b = ShapeBuild()
	root := shape_of(module, b, ty)
	bytes := image_bytes(b, root)
	lines.append(
		f"@.shape.image.{ty} = private unnamed_addr constant [{bytes.length()} x i8] c\"{bytes_literal(bytes)}\", align 8"
	)

	var entries = List[String]()

	for at in 0..b.shapes.length() {
		var sym = "null"

		if wants_descriptor(b, at) and not is_scalar_kind(b.shapes[at].kind) {
			t := b.types[at]

			if t >= MIR_TY_NULLABLE_BASE and t < MIR_TY_RESULT_BASE {
				opts[t] = layout_of(module, t)
				sym = f"@.desc_opt.{t}"
			} else if (
				b.shapes[at].kind == SK_LIST
				or b.shapes[at].kind == SK_MAP
				or b.shapes[at].kind == SK_SET
				or b.shapes[at].kind == SK_RECORD
				or b.shapes[at].kind == SK_ALTERNATIVE
			) {
				sym = type_desc_sym(t)
			}
		}

		ctor := if b.shapes[at].flags == 16 {
			f"@.json_tree_ctor.{b.types[at]}"
		} else {
			"null"
		}
		entries.append(
			f"[5 x ptr] [ptr {sym}, ptr null, ptr null, ptr null, ptr {ctor}]"
		)

		if ctor != "null" and not ctors.contains(b.types[at]) {
			ctors[b.types[at]] = true
			tree_ctor_ir(module, b.types[at], lines)
		}
	}

	lines.append(
		f"@.shape.hooks.{ty} = private unnamed_addr constant [{entries.length()} x [5 x ptr]] [{entries.join(", ")}]"
	)

	var defaults = "null"
	var slots = List[String]()

	for mi in 0..b.members.length() {
		thunk := b.members[mi].thunk

		if thunk == 0 {
			slots.append("ptr null")
			continue
		}

		fn_name := module.funcs[thunk - 1].name
		fty := llvm_ty(module, b.types[b.members[mi].shape])
		lines.append(
			f"define internal void @.shape_default.{ty}.{mi}(ptr %out, ptr %rec) \{"
		)
		lines.append(f"  %v = call {fty} @ms_fn_{fn_name}()")
		lines.append(f"  store {fty} %v, ptr %out")
		lines.append("  ret void")
		lines.append("}")
		slots.append(f"ptr @.shape_default.{ty}.{mi}")
	}

	if slots.any(sl => sl != "ptr null") {
		defaults = f"@.shape.defaults.{ty}"
		lines.append(
			f"@.shape.defaults.{ty} = private unnamed_addr constant [{slots.length()} x ptr] [{slots.join(", ")}]"
		)
	}

	lines.append(
		f"@.shape.{ty} = private unnamed_addr constant \{ ptr, ptr, ptr \} \{ ptr @.shape.image.{ty}, ptr @.shape.hooks.{ty}, ptr {defaults} \}"
	)
}
