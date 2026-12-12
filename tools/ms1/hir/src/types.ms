// Compact UInt32 type IDs and interned SoA TypePool for HIR and MIR.

// Fixed primitive type IDs (stable across modules and passes).
export TY_ERROR UInt32 := 0
export TY_VOID UInt32 := 1
export TY_BOOL UInt32 := 2
export TY_INT UInt32 := 3
export TY_STRING UInt32 := 4
export TY_INT8 UInt32 := 5
export TY_INT16 UInt32 := 6
export TY_INT32 UInt32 := 7
export TY_UINT8 UInt32 := 8
export TY_UINT16 UInt32 := 9
export TY_UINT32 UInt32 := 10
export TY_UINT64 UInt32 := 11
export TY_FLOAT32 UInt32 := 12
export TY_FLOAT64 UInt32 := 13
export TY_BYTES UInt32 := 14
export TY_ERROR_VAL UInt32 := 15
export TY_NULL UInt32 := 16
export TY_ANY UInt32 := 17
// The type of an expression that never returns, such as a call of `panic`; it fits
// wherever a value is expected.
export TY_NEVER UInt32 := 18
// `BytesBuilder` has the representation of `Bytes` but its own name and methods.
export TY_BYTES_BUILDER UInt32 := 19
export TY_STRUCT_BASE UInt32 := 100
export TY_ENUM_BASE UInt32 := 10000
export TY_LIST_BASE UInt32 := 15000
export TY_MAP_BASE UInt32 := 17500
export TY_SET_BASE UInt32 := 18500
export TY_PROMISE_BASE UInt32 := 19000
export TY_FN_BASE UInt32 := 19500
export TY_RESULT_BASE UInt32 := 20000
export TY_NULLABLE_BASE UInt32 := 40000

export fn is_struct_ty(ty UInt32) Bool => ty >= TY_STRUCT_BASE and ty < TY_ENUM_BASE

export fn struct_idx(ty UInt32) Int => (ty - TY_STRUCT_BASE).to_int()

export fn is_enum_ty(ty UInt32) Bool => ty >= TY_ENUM_BASE and ty < TY_LIST_BASE

export fn enum_idx(ty UInt32) Int => (ty - TY_ENUM_BASE).to_int()

export fn is_list_ty(ty UInt32) Bool => ty >= TY_LIST_BASE and ty < TY_MAP_BASE

export fn list_idx(ty UInt32) Int => (ty - TY_LIST_BASE).to_int()

export fn is_map_ty(ty UInt32) Bool => ty >= TY_MAP_BASE and ty < TY_SET_BASE

export fn map_idx(ty UInt32) Int => (ty - TY_MAP_BASE).to_int()

export fn is_set_ty(ty UInt32) Bool => ty >= TY_SET_BASE and ty < TY_PROMISE_BASE

export fn set_idx(ty UInt32) Int => (ty - TY_SET_BASE).to_int()

export fn is_promise_ty(ty UInt32) Bool => (ty >= TY_PROMISE_BASE and ty < TY_FN_BASE)

export fn promise_idx(ty UInt32) Int => (ty - TY_PROMISE_BASE).to_int()

export fn is_fn_ty(ty UInt32) Bool => ty >= TY_FN_BASE and ty < TY_RESULT_BASE

export fn fn_ty_idx(ty UInt32) Int => (ty - TY_FN_BASE).to_int()

export fn is_nullable_ty(ty UInt32) Bool => ty >= TY_NULLABLE_BASE

export fn nullable_inner(ty UInt32) UInt32 => ty - TY_NULLABLE_BASE

export fn make_nullable_ty(
	inner UInt32
) UInt32 => if is_nullable_ty(inner) { inner } else { TY_NULLABLE_BASE + inner }

export fn is_result_ty(
	ty UInt32
) Bool => (ty >= TY_RESULT_BASE and ty < TY_NULLABLE_BASE)

export fn result_idx(ty UInt32) Int => (ty - TY_RESULT_BASE).to_int()

// TypePool compound kind tags.
export TYK_PRIM UInt8 := 0
export TYK_OPT UInt8 := 1
export TYK_RESULT UInt8 := 2
export TYK_LIST UInt8 := 3
export TYK_MAP UInt8 := 4
export TYK_SET UInt8 := 5
export TYK_PROMISE UInt8 := 6
export TYK_BORROW UInt8 := 7
export TYK_FN UInt8 := 8
export TYK_NOMINAL UInt8 := 9

export fn resolve_primitive_type(name &String) UInt32 {
	if name == "Void" { return TY_VOID }
	if name == "Bool" { return TY_BOOL }
	if name == "Int" or name == "Int64" { return TY_INT }
	if name == "String" { return TY_STRING }
	if name == "Int8" { return TY_INT8 }
	if name == "Int16" { return TY_INT16 }
	if name == "Int32" { return TY_INT32 }
	if name == "UInt8" { return TY_UINT8 }
	if name == "UInt16" { return TY_UINT16 }
	if name == "UInt32" { return TY_UINT32 }
	if name == "UInt64" or name == "UInt" { return TY_UINT64 }
	if name == "Float32" { return TY_FLOAT32 }
	if name == "Float" or name == "Float64" { return TY_FLOAT64 }
	if name == "Bytes" { return TY_BYTES }
	if name == "BytesBuilder" { return TY_BYTES_BUILDER }
	if name == "Never" { return TY_NEVER }

	return TY_ERROR
}

// Whether `ty` is stored as a runtime byte list: `Bytes` and `BytesBuilder`.
export fn is_bytes_repr(ty UInt32) Bool => ty == TY_BYTES or ty == TY_BYTES_BUILDER

export fn is_int_type(
	ty UInt32
) Bool => (ty == TY_INT or (ty >= TY_INT8 and ty <= TY_UINT64))

export fn is_unsigned_int(ty UInt32) Bool => ty >= TY_UINT8 and ty <= TY_UINT64

export fn is_float_type(ty UInt32) Bool => ty == TY_FLOAT32 or ty == TY_FLOAT64

export fn is_numeric_type(ty UInt32) Bool => is_int_type(ty) or is_float_type(ty)

export fn type_display(ty UInt32) String {
	if is_result_ty(ty) { return "Result" }
	if is_nullable_ty(ty) { return f"{type_display(nullable_inner(ty))}?" }
	if ty == TY_VOID { return "Void" }
	if ty == TY_BOOL { return "Bool" }
	if ty == TY_INT { return "Int" }
	if ty == TY_STRING { return "String" }
	if ty == TY_INT8 { return "Int8" }
	if ty == TY_INT16 { return "Int16" }
	if ty == TY_INT32 { return "Int32" }
	if ty == TY_UINT8 { return "UInt8" }
	if ty == TY_UINT16 { return "UInt16" }
	if ty == TY_UINT32 { return "UInt32" }
	if ty == TY_UINT64 { return "UInt64" }
	if ty == TY_FLOAT32 { return "Float32" }
	if ty == TY_FLOAT64 { return "Float" }
	if ty == TY_BYTES { return "Bytes" }
	if ty == TY_BYTES_BUILDER { return "BytesBuilder" }
	if ty == TY_ERROR_VAL { return "Error" }
	if ty == TY_NULL { return "null" }
	if ty == TY_ANY { return "Any" }
	if ty == TY_NEVER { return "Never" }

	return "<error>"
}

export type TypePool {
	kinds List[UInt8]
	a List[UInt32]
	b List[UInt32]
	names List[String]
	intern Map[String, UInt32]
}

export fn type_pool_new() TypePool {
	var p = TypePool([], [], [], [], Map[String, UInt32]())
	prims := [
		"<error>", "Void", "Bool", "Int", "String", "Int8", "Int16", "Int32", "UInt8",
		"UInt16", "UInt32", "UInt64", "Float32", "Float", "Bytes", "Error", "null",
		"Any", "Never", "BytesBuilder"
	]

	for name in prims {
		p.kinds.append(TYK_PRIM)
		p.a.append(0)
		p.b.append(0)
		p.names.append(name.clone())
	}

	return p
}

fn var TypePool.intern_compound(kind UInt8, a, b UInt32, key, label String) UInt32 {
	existing := self.intern.get(key)
	if existing != null { return existing }

	id := self.kinds.length().to_uint32() or 0
	self.kinds.append(kind)
	self.a.append(a)
	self.b.append(b)
	self.names.append(label)
	self.intern.add(key, id)
	return id
}

fn var TypePool.opt(inner UInt32) UInt32 => self.intern_compound(
	TYK_OPT, inner, 0, f"?{inner}", f"{self.display(inner)}?"
)

fn var TypePool.result(ok_ty, err_ty UInt32) UInt32 => self.intern_compound(
	TYK_RESULT, ok_ty, err_ty, f"!{ok_ty}:{err_ty}",
	f"{self.display(ok_ty)}!{self.display(err_ty)}"
)

fn var TypePool.list(elem UInt32) UInt32 => self.intern_compound(
	TYK_LIST, elem, 0, f"L{elem}", f"List[{self.display(elem)}]"
)

fn var TypePool.map(k, v UInt32) UInt32 => self.intern_compound(
	TYK_MAP, k, v, f"M{k}:{v}", f"Map[{self.display(k)}, {self.display(v)}]"
)

fn var TypePool.set(elem UInt32) UInt32 => self.intern_compound(
	TYK_SET, elem, 0, f"S{elem}", f"Set[{self.display(elem)}]"
)

fn var TypePool.promise(inner UInt32) UInt32 => self.intern_compound(
	TYK_PROMISE, inner, 0, f"P{inner}", f"Promise[{self.display(inner)}]"
)

fn var TypePool.borrow(inner UInt32) UInt32 => self.intern_compound(
	TYK_BORROW, inner, 0, f"&{inner}", f"&{self.display(inner)}"
)

fn var TypePool.nominal(mod_id UInt32, name &String) UInt32 => self.intern_compound(
	TYK_NOMINAL, mod_id, 0, f"N{mod_id}:{name}", name.clone()
)

fn TypePool.kind(id UInt32) UInt8 {
	idx := id.to_int()
	if idx >= self.kinds.length().to_int_wrapping() { return TYK_PRIM }

	return self.kinds[idx]
}

fn TypePool.inner(id UInt32) UInt32 {
	idx := id.to_int()
	if idx >= self.a.length().to_int_wrapping() { return TY_ERROR }

	return self.a[idx]
}

fn TypePool.display(id UInt32) String {
	idx := id.to_int()
	if idx < self.names.length().to_int_wrapping() { return self.names[idx].clone() }

	return "<error>"
}
