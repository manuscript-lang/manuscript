// How a call to a generic native (`msrt_promise_put[T]`) is shaped, shared by the back
// ends: the native's parameter kinds say which operands pass by address and where the
// type descriptors go, which the written operands do not carry.
import (
	MIR_TY_ENUM_BASE,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MirModule,
	mir_is_bytes,
	mir_result_ok from "./mir.ms",
	NS_ADDR_IN,
	NS_ADDR_MUT,
	NS_ELEM_DESC,
	NS_ERR_SLOT,
	NS_HAS_RAW,
	NS_KEY_DESC,
	NS_SHAPE,
	NS_STR_MUT,
	NS_TREE_CTOR,
	NS_VALUE_DESC,
	NS_VAL_DESC from "@natives/native_sig_types.ms",
)

// The runtime function a generic extern instance (`msrt_promise_put__M3`) stands for.
export fn native_symbol(name &String) String {
	parts := name.split("__M")
	return parts[0].clone()
}

// The native's parameter kinds when it takes a type descriptor of a generic value
// (`msrt_promise_put[T]`), else none: such a call passes the value's address and the
// descriptor, which the written operands do not carry.
export fn described_kinds(module &MirModule, name &String) List[Int] {
	kinds := module.described_natives.get(native_symbol(name)) or []
	return kinds.clone()
}

// How many of `kinds` take a written operand or descriptor: the out slot and error slot
// of a `T?` or `T!` result come after them.
export fn described_count(kinds &List[Int], ret UInt32) Int {
	var n = kinds.length()
	if ret < MIR_TY_RESULT_BASE or n == 0 { return n.to_int_wrapping() }

	if kinds[n - 1] == NS_ERR_SLOT { n -= 1 }
	if n > 0 and kinds[n - 1] == NS_ADDR_MUT { n -= 1 }
	return n.to_int_wrapping()
}

// Whether a described `T!` native always expects an out-slot pointer before its error
// slot (even when `T` is `Void`, as in `msstd_json_decode`).
export fn result_has_out_slot(kinds &List[Int]) Bool {
	var n = kinds.length()
	if n == 0 { return false }

	if kinds[n - 1] == NS_ERR_SLOT { n -= 1 }
	return n > 0 and kinds[n - 1] == NS_ADDR_MUT
}

// The type a generic native's descriptor stands for: the last value passed by address,
// else the payload of its optional or result.
export fn described_type(
	module &MirModule, has_addressed Bool, addressed, ret UInt32
) UInt32 {
	if has_addressed { return addressed }
	if ret >= MIR_TY_NULLABLE_BASE { return ret - MIR_TY_NULLABLE_BASE }
	if ret >= MIR_TY_RESULT_BASE { return mir_result_ok(module, ret) }

	return ret
}

// Whether `kind` is a type descriptor or shape table the compiler passes ahead of an
// operand.
export fn is_desc_kind(kind Int) Bool {
	return kind == NS_VALUE_DESC or kind == NS_SHAPE or is_collection_desc(kind)
}

export fn has_shape_kind(kinds &List[Int]) Bool => kinds.contains(NS_SHAPE)

export fn has_tree_ctor_kind(kinds &List[Int]) Bool => kinds.contains(NS_TREE_CTOR)

// The 0-based MIR parameter index corresponding to `NS_ADDR_IN` in a described native's
// `kinds` list (skipping synthetic descriptor/shape/tree-ctor args), or -1 if absent.
export fn shape_addr_in_param(kinds &List[Int]) Int {
	var param_idx = 0

	for k in kinds {
		if k == NS_ADDR_IN { return param_idx }
		if is_desc_kind(k) or k == NS_TREE_CTOR { continue }

		param_idx += 1
	}

	return -1
}

// Whether `kind` asks for the descriptor of a collection's element, key or value.
export fn is_collection_desc(kind Int) Bool {
	return kind == NS_ELEM_DESC or kind == NS_KEY_DESC or kind == NS_VAL_DESC
}

// Whether `ty` is a list, a set or a map.
export fn is_collection_ty(ty UInt32) Bool {
	return (mir_is_bytes(ty) or (ty >= MIR_TY_LIST_BASE and ty < MIR_TY_PROMISE_BASE))
}

// The type the descriptor `kind` stands for in collection type `coll`: a list's
// element, a set's element or a map's key, a map's value.
export fn collection_desc_type(module &MirModule, kind Int, coll UInt32) UInt32 {
	if mir_is_bytes(coll) { return MIR_TY_UINT8 }

	if coll >= MIR_TY_MAP_BASE and coll < MIR_TY_SET_BASE {
		mi := (coll - MIR_TY_MAP_BASE).to_int()
		return if kind == NS_VAL_DESC { module.map_vals[mi] } else { module.map_keys[mi] }
	}

	if coll >= MIR_TY_SET_BASE and coll < MIR_TY_PROMISE_BASE {
		return module.map_keys[(coll - MIR_TY_SET_BASE).to_int()]
	}
	if coll >= MIR_TY_LIST_BASE and coll < MIR_TY_MAP_BASE {
		return module.list_elems[(coll - MIR_TY_LIST_BASE).to_int()]
	}

	return MIR_TY_VOID
}

// Whether `pty` at parameter kind index `ki` is a record of optionals flattened into
// `(has, value)` pairs for a native.
export fn is_raw_record(kinds &List[Int], ki, limit Int, pty UInt32) Bool {
	return (
		ki < limit and kinds[ki] == NS_HAS_RAW and pty >= MIR_TY_STRUCT_BASE
		and pty < MIR_TY_ENUM_BASE
	)
}

// How many parameter kinds the written parameter `pty` takes from `ki`: a
// `(has, value)` pair for an optional, one pair per field for a record of optionals.
export fn kind_span(
	module &MirModule, kinds &List[Int], ki, limit Int, pty UInt32
) Int {
	if ki >= limit { return 0 }
	if kinds[ki] != NS_HAS_RAW { return 1 }
	if pty >= MIR_TY_NULLABLE_BASE { return 2 }
	if is_raw_record(kinds, ki, limit, pty) {
		return (
			2 * module.structs[(pty - MIR_TY_STRUCT_BASE).to_int()].field_types.length()
		).to_int_wrapping()
	}

	return 1
}

// Whether a `T!` native's last parameter is the String it fills, with no error slot.
export fn result_in_place(kinds &List[Int]) Bool {
	return not kinds.is_empty() and kinds[kinds.length() - 1] == NS_STR_MUT
}
