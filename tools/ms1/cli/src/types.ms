// Type table, interning, unification (UnionFind), and substitution.
import (
	Pool from "@std/collections/pool.ms",
	UnionFind from "@std/collections/union_find.ms",
)

export enum PrimKind {
	Void
	Bool
	Int
	Int8
	Int16
	Int32
	Int64
	UInt
	UInt8
	UInt16
	UInt32
	UInt64
	Float
	Float32
	Float64
	String
	Bytes
	Never
	ErrorTy
	Unknown
}

export enum TyData {
	Prim(kind PrimKind)
	Named(mod_idx UInt32, name String, args List[UInt32])
	Borrow(inner UInt32, is_var Bool)
	Nullable(inner UInt32)
	Result(inner UInt32)
	ListTy(elem UInt32)
	MapTy(key, val UInt32)
	SetTy(elem UInt32)
	FnTy(params List[UInt32], ret UInt32)
	ArrayTy(elem UInt32, size Int)
	UnionTy(parts List[UInt32])
	TypeVar(var_id UInt32)
	TypeParam(name String)
}

export type TyTable {
	pool Pool[TyData] = Pool[TyData]()
	var_uf UnionFind = UnionFind()
	var_bound Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// Cached builtin type IDs (indices 0..19)
	t_void UInt32 = 0
	t_bool UInt32 = 1
	t_int UInt32 = 2
	t_i8 UInt32 = 3
	t_i16 UInt32 = 4
	t_i32 UInt32 = 5
	t_i64 UInt32 = 6
	t_uint UInt32 = 7
	t_u8 UInt32 = 8
	t_u16 UInt32 = 9
	t_u32 UInt32 = 10
	t_u64 UInt32 = 11
	t_float UInt32 = 12
	t_f32 UInt32 = 13
	t_f64 UInt32 = 14
	t_string UInt32 = 15
	t_bytes UInt32 = 16
	t_never UInt32 = 17
	t_error UInt32 = 18
	t_unknown UInt32 = 19
}

export fn new_ty_table() TyTable {
	var t = TyTable()
	t.t_void = t.add(TyData.Prim(PrimKind.Void))
	t.t_bool = t.add(TyData.Prim(PrimKind.Bool))
	t.t_int = t.add(TyData.Prim(PrimKind.Int))
	t.t_i8 = t.add(TyData.Prim(PrimKind.Int8))
	t.t_i16 = t.add(TyData.Prim(PrimKind.Int16))
	t.t_i32 = t.add(TyData.Prim(PrimKind.Int32))
	t.t_i64 = t.add(TyData.Prim(PrimKind.Int64))
	t.t_uint = t.add(TyData.Prim(PrimKind.UInt))
	t.t_u8 = t.add(TyData.Prim(PrimKind.UInt8))
	t.t_u16 = t.add(TyData.Prim(PrimKind.UInt16))
	t.t_u32 = t.add(TyData.Prim(PrimKind.UInt32))
	t.t_u64 = t.add(TyData.Prim(PrimKind.UInt64))
	t.t_float = t.add(TyData.Prim(PrimKind.Float))
	t.t_f32 = t.add(TyData.Prim(PrimKind.Float32))
	t.t_f64 = t.add(TyData.Prim(PrimKind.Float64))
	t.t_string = t.add(TyData.Prim(PrimKind.String))
	t.t_bytes = t.add(TyData.Prim(PrimKind.Bytes))
	t.t_never = t.add(TyData.Prim(PrimKind.Never))
	t.t_error = t.add(TyData.Prim(PrimKind.ErrorTy))
	t.t_unknown = t.add(TyData.Prim(PrimKind.Unknown))
	return t
}

fn var TyTable.add(data TyData) UInt32 {
	id := self.pool.add(data)
	return id.raw
}

fn TyTable.get(id UInt32) &TyData {
	// Workaround for #9370 (lower_reader on Pool[T].at with large enums); switch back
	// to pool.at once fixed.
	return self.pool.values()[id.to_uint64()]
}

fn var TyTable.fresh_var() UInt32 {
	vid := self.var_uf.add()
	return self.add(TyData.TypeVar(vid))
}

fn TyTable.builtin_by_name(name &String) UInt32? {
	return match name {
		"Void" => self.t_void
		"Bool" => self.t_bool
		"Int" => self.t_int
		"Int8" => self.t_i8
		"Int16" => self.t_i16
		"Int32" => self.t_i32
		"Int64" => self.t_i64
		"UInt" => self.t_uint
		"UInt8" => self.t_u8
		"UInt16" => self.t_u16
		"UInt32" => self.t_u32
		"UInt64" => self.t_u64
		"Float" => self.t_float
		"Float32" => self.t_f32
		"Float64" => self.t_f64
		"String" => self.t_string
		"Bytes" => self.t_bytes
		"Never" => self.t_never
		"Error" => self.t_error
		_ => null
	}
}

fn var TyTable.resolve(id UInt32) UInt32 {
	var cur = id

	for _step in 0..self.pool.length() {
		next := match self.get(cur) {
			TypeVar(v) => {
				root := self.var_uf.find(v)
				self.var_bound.get(root)
			}
			_ => null
		}

		if next == null or next == cur { break }

		cur = next
	}

	return cur
}

fn var TyTable.unwrap_borrow(id UInt32) UInt32 {
	r := self.resolve(id)

	return match self.get(r) {
		Borrow(inner, _) => self.resolve(inner)
		_ => r
	}
}

fn prim_is_unsigned(k PrimKind) Bool {
	return match k {
		UInt | UInt8 | UInt16 | UInt32 | UInt64 => true
		_ => false
	}
}

fn prim_is_heap(k PrimKind) Bool {
	return match k {
		String | Bytes | ErrorTy => true
		_ => false
	}
}

fn prim_is_unknown_or_never(k PrimKind) Bool {
	return match k {
		Unknown | Never => true
		_ => false
	}
}

fn prim_name(k PrimKind) String {
	return match k {
		Void => "Void"
		Bool => "Bool"
		Int => "Int"
		Int8 => "Int8"
		Int16 => "Int16"
		Int32 => "Int32"
		Int64 => "Int64"
		UInt => "UInt"
		UInt8 => "UInt8"
		UInt16 => "UInt16"
		UInt32 => "UInt32"
		UInt64 => "UInt64"
		Float => "Float"
		Float32 => "Float32"
		Float64 => "Float64"
		String => "String"
		Bytes => "Bytes"
		Never => "Never"
		ErrorTy => "Error"
		Unknown => "?"
	}
}

fn var TyTable.is_int(id UInt32) Bool {
	r := self.unwrap_borrow(id)

	return match self.get(r) {
		Prim(k) => prim_is_int(k)
		_ => false
	}
}

fn var TyTable.is_unsigned(id UInt32) Bool {
	r := self.unwrap_borrow(id)

	return match self.get(r) {
		Prim(k) => prim_is_unsigned(k)
		_ => false
	}
}

fn var TyTable.is_float(id UInt32) Bool {
	r := self.unwrap_borrow(id)

	return match self.get(r) {
		Prim(k) => prim_is_float(k)
		_ => false
	}
}

fn var TyTable.is_heap_owned(id UInt32) Bool {
	r := self.resolve(id)

	return match self.get(r) {
		Borrow(_, _) => false
		Prim(k) => prim_is_heap(k)
		ListTy(_) | MapTy(_, _) | SetTy(_) | FnTy(_, _) => true
		Nullable(inner) | Result(inner) => self.is_heap_owned(inner)
		Named(_, _, _) => true
		_ => false
	}
}

fn var TyTable.unify_var(va UInt32, db &TyData, rb UInt32) Bool {
	root := self.var_uf.find(va)

	match db {
		TypeVar(vb) => void self.var_uf.union(root, self.var_uf.find(vb))
		_ => self.var_bound.add(root, rb)
	}

	return true
}

fn unify_prim(ka PrimKind, db &TyData) Bool {
	return match db {
		Prim(kb) => ka == kb or (prim_is_int(ka) and prim_is_int(kb)) or (
			prim_is_float(ka) and prim_is_float(kb)
		)
		_ => false
	}
}

fn var TyTable.unify_nullable(ia UInt32, db &TyData, rb UInt32) Bool {
	return match db {
		Nullable(ib) => self.unify(ia, ib)
		_ => self.unify(ia, rb)
	}
}

fn var TyTable.unify_result(ia UInt32, db &TyData) Bool {
	return match db {
		Result(ib) => self.unify(ia, ib)
		_ => false
	}
}

fn var TyTable.unify_list(ea UInt32, db &TyData) Bool {
	return match db {
		ListTy(eb) => self.unify(ea, eb)
		_ => false
	}
}

fn var TyTable.unify_map(ka, va UInt32, db &TyData) Bool {
	return match db {
		MapTy(kb, vb) => self.unify(ka, kb) and self.unify(va, vb)
		_ => false
	}
}

fn var TyTable.unify_set(ea UInt32, db &TyData) Bool {
	return match db {
		SetTy(eb) => self.unify(ea, eb)
		_ => false
	}
}

fn var TyTable.unify_named(ma UInt32, na &String, aa &List[UInt32], db &TyData) Bool {
	return match db {
		Named(mb, nb, ab) => {
			if ma != mb or na != nb or aa.length() != ab.length() { return false }

			for i in 0..aa.length() {
				if not self.unify(aa[i], ab[i]) { return false }
			}
			true
		}
		_ => false
	}
}

fn var TyTable.unify_fn(pa &List[UInt32], reta UInt32, db &TyData) Bool {
	return match db {
		FnTy(pb, retb) => {
			if pa.length() != pb.length() { return false }

			for i in 0..pa.length() {
				if not self.unify(pa[i], pb[i]) { return false }
			}
			self.unify(reta, retb)
		}
		_ => false
	}
}

fn var TyTable.unify(a, b UInt32) Bool {
	ra := self.resolve(a)
	rb := self.resolve(b)
	if ra == rb { return true }

	da := self.get(ra).clone()
	db := self.get(rb).clone()
	if is_unknown_or_never(da) or is_unknown_or_never(db) { return true }

	match da {
		TypeVar(va) => return self.unify_var(va, db, rb)
		_ => void
	}

	match db {
		TypeVar(vb) => {
			self.var_bound.add(self.var_uf.find(vb), ra)
			return true
		}
		Borrow(inner, _) => return self.unify(ra, inner)
		_ => void
	}

	return match da {
		Borrow(inner, _) => self.unify(inner, rb)
		Prim(ka) => unify_prim(ka, db)
		Nullable(ia) => self.unify_nullable(ia, db, rb)
		Result(ia) => self.unify_result(ia, db)
		ListTy(ea) => self.unify_list(ea, db)
		MapTy(ka, va) => self.unify_map(ka, va, db)
		SetTy(ea) => self.unify_set(ea, db)
		Named(ma, na, aa) => self.unify_named(ma, na, aa, db)
		FnTy(pa, reta) => self.unify_fn(pa, reta, db)
		_ => false
	}
}

fn is_unknown_or_never(d &TyData) Bool {
	return match d {
		Prim(k) => prim_is_unknown_or_never(k)
		TypeParam(_) => true
		_ => false
	}
}

fn prim_is_int(k PrimKind) Bool {
	return match k {
		Int | Int8 | Int16 | Int32 | Int64 | UInt | UInt8 | UInt16 | UInt32 | UInt64 => true
		_ => false
	}
}

fn prim_is_float(k PrimKind) Bool {
	return match k {
		Float | Float32 | Float64 => true
		_ => false
	}
}

fn var TyTable.name_of(id UInt32) String {
	r := self.resolve(id)

	return match self.get(r).clone() {
		Prim(k) => prim_name(k)
		Named(_, n, args) => if args.is_empty() {
			n
		} else {
			f"{n}[{args.map(a => self.name_of(a)).join(", ")}]"
		}
		Borrow(inner, is_v) => if is_v { f"var &{self.name_of(inner)}" } else { f"&{self.name_of(inner)}" }
		Nullable(inner) => f"{self.name_of(inner)}?"
		Result(inner) => f"{self.name_of(inner)}!"
		ListTy(e) => f"List[{self.name_of(e)}]"
		MapTy(k, v) => f"Map[{self.name_of(k)}, {self.name_of(v)}]"
		SetTy(e) => f"Set[{self.name_of(e)}]"
		FnTy(ps, rt) => f"fn({ps.map(p => self.name_of(p)).join(", ")}) {self.name_of(rt)}"
		ArrayTy(e, sz) => f"[{self.name_of(e)}; {sz}]"
		UnionTy(ps) => ps.map(p => self.name_of(p)).join(" | ")
		TypeVar(v) => f"T{v}"
		TypeParam(n) => n
	}
}
