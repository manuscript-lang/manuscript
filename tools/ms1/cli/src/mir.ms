// Typed SSA Mid-level IR (MIR), text printer (--emit mir), and structural verifier.
import TextWriter from "@std/text/writer.ms"

export enum MirTy {
	MVoid
	MBool
	MInt
	MUInt
	MFloat
	MStr
	MPtr
	MList
	MStruct(id UInt32)
	MEnum(id UInt32)
}

export enum MirBinOp {
	Add
	Sub
	Mul
	Div
	Rem
	BitAnd
	BitOr
	BitXor
	Shl
	Shr
	Ushr
}

export enum MirCmpOp {
	Eq
	Ne
	Lt
	Le
	Gt
	Ge
	ULt
	ULe
	UGt
	UGe
}

export enum MirUnaryOp {
	Neg
	Not
	BitNot
}

export enum MirOp {
	ConstInt(val Int)
	ConstBool(val Bool)
	ConstFloat(val Float)
	ConstStr(str_id UInt32)
	ConstVoid
	Copy(src UInt32)
	Bin(op MirBinOp, lhs, rhs UInt32)
	Cmp(op MirCmpOp, lhs, rhs UInt32)
	Unary(op MirUnaryOp, operand UInt32)
	Slot(ty MirTy)
	Load(slot UInt32)
	Store(slot, val UInt32)
	StructNew(struct_id UInt32, fields List[UInt32])
	StructGet(obj, field_idx UInt32)
	StructSet(slot, field_idx, val UInt32)
	EnumNew(enum_id, tag UInt32, payloads List[UInt32])
	EnumTag(obj UInt32)
	EnumGet(obj, field_idx UInt32)
	ListNew(elem_ty MirTy, items List[UInt32])
	ListLen(list_val UInt32)
	ListGet(list_val, idx UInt32)
	ListAppend(list_slot, item UInt32)
	StrConcat(lhs, rhs UInt32)
	StrEq(lhs, rhs UInt32)
	StrLen(s UInt32)
	ToStr(val UInt32, src_ty MirTy)
	Print(val UInt32)
	HostArgs(first Int)
	Call(fn_name String, args List[UInt32])
	ExternCall(sym String, args List[UInt32])
	Drop(val UInt32, ty MirTy)
}

export type MirInst {
	res UInt32
	ty MirTy
	op MirOp
}

export type SwitchCase {
	value Int
	target UInt32
}

export enum MirTerm {
	Br(target UInt32)
	CondBr(cond, then_bb, else_bb UInt32)
	Switch(val UInt32, cases List[SwitchCase], default_bb UInt32)
	Ret(val UInt32?)
	Fault(msg String)
	Unreachable
}

export type MirBlock {
	id UInt32
	insts List[MirInst] = []
	term MirTerm = MirTerm.Unreachable
}

export type MirParam {
	name String
	ty MirTy
}

export type MirFunc {
	name String
	params List[MirParam]
	ret MirTy
	blocks List[MirBlock] = []
	next_val UInt32 = 0
	is_entry, is_exported Bool = false
}

export type MirStructDef {
	name String
	field_names List[String]
	field_tys List[MirTy]
}

export type MirExtern {
	name String
	param_tys List[MirTy]
	ret MirTy
}

export type MirModule {
	structs List[MirStructDef] = []
	strings List[String] = []
	externs List[MirExtern] = []
	funcs List[MirFunc] = []
}

fn var MirModule.intern_str(s &String) UInt32 {
	for i in 0..self.strings.length() {
		if self.strings[i] == s { return i.to_uint32() or 0 }
	}

	id := self.strings.length().to_uint32() or 0
	self.strings.append(s.clone())
	return id
}

export fn mir_ty_str(ty &MirTy) String {
	return match ty {
		MVoid => "void"
		MBool => "bool"
		MInt => "i64"
		MUInt => "u64"
		MFloat => "f64"
		MStr => "str"
		MPtr => "ptr"
		MList => "list"
		MStruct(id) => f"struct#{id}"
		MEnum(id) => f"enum#{id}"
	}
}

export fn print_mir(m &MirModule) String {
	var w = TextWriter(step: "  ")

	for f in m.funcs {
		ps := f.params.map(p => f"{p.name}: {mir_ty_str(p.ty)}").join(", ")
		w.line(f"fn {f.name}({ps}) -> {mir_ty_str(f.ret)} \{")
		w.indent(
			(var iw) => {
				for bb in f.blocks {
					iw.line(f"bb{bb.id}:")

					iw.indent(
						(var bw) => {
							for inst in bb.insts {
								bw.line(
									f"v{inst.res}: {mir_ty_str(inst.ty)} = {format_op(inst.op)}"
								)
							} bw.line(format_term(bb.term))
						}
					)
				} }
		)
		w.line("}")
		w.line()
	}

	return w.finish()
}

fn format_op(op &MirOp) String {
	return match op {
		ConstInt(v) => f"const.i64 {v}"
		ConstBool(v) => f"const.bool {v}"
		ConstFloat(v) => f"const.f64 {v}"
		ConstStr(id) => f"const.str #{id}"
		ConstVoid => "const.void"
		Copy(s) => f"copy v{s}"
		Bin(_, l, r) => f"bin v{l}, v{r}"
		Cmp(_, l, r) => f"cmp v{l}, v{r}"
		Unary(_, x) => f"unary v{x}"
		Slot(t) => f"slot {mir_ty_str(t)}"
		Load(s) => f"load v{s}"
		Store(s, v) => f"store v{s}, v{v}"
		StructNew(id, fs) => f"struct.new #{id}({fs.map(v => f"v{v}").join(", ")})"
		StructGet(o, fi) => f"struct.get v{o}.{fi}"
		StructSet(s, fi, v) => f"struct.set v{s}.{fi} = v{v}"
		EnumNew(id, tag, ps) => f"enum.new #{id}.{tag}({ps.map(v => f"v{v}").join(", ")})"
		EnumTag(o) => f"enum.tag v{o}"
		EnumGet(o, fi) => f"enum.get v{o}.{fi}"
		ListNew(_, items) => f"list.new [{items.map(v => f"v{v}").join(", ")}]"
		ListLen(l) => f"list.len v{l}"
		ListGet(l, i) => f"list.get v{l}[v{i}]"
		ListAppend(s, it) => f"list.append v{s}, v{it}"
		StrConcat(l, r) => f"str.concat v{l}, v{r}"
		StrEq(l, r) => f"str.eq v{l}, v{r}"
		StrLen(s) => f"str.len v{s}"
		ToStr(v, _) => f"to_str v{v}"
		Print(v) => f"print v{v}"
		HostArgs(first) => f"host_args {first}"
		Call(nm, args) => f"call {nm}({args.map(v => f"v{v}").join(", ")})"
		ExternCall(sym, args) => f"extern {sym}({args.map(v => f"v{v}").join(", ")})"
		Drop(v, _) => f"drop v{v}"
	}
}

fn format_term(t &MirTerm) String {
	return match t {
		Br(tgt) => f"br bb{tgt}"
		CondBr(c, tb, eb) => f"condbr v{c} ? bb{tb} : bb{eb}"
		Switch(v, cases, def) => {
			cs := cases.map(c => f"{c.value} => bb{c.target}").join(", ")
			f"switch v{v} [{cs}] else bb{def}"
		}
		Ret(v) => if v != null { f"ret v{v}" } else { "ret" }
		Fault(msg) => f"fault \"{msg}\""
		Unreachable => "unreachable"
	}
}

export fn verify_mir(m &MirModule) List[String] {
	var errs = List[String]()

	for f in m.funcs {
		nbb := f.blocks.length().to_uint32() or 0

		if nbb == 0 {
			errs.append(f"function '{f.name}' has no basic blocks")
			continue
		}

		for bb in f.blocks {
			match bb.term {
				Br(t) => if t >= nbb {
					errs.append(f"{f.name}: bb{bb.id} invalid branch target bb{t}")
				}
				CondBr(_, t, e) => {
					if t >= nbb or e >= nbb {
						errs.append(f"{f.name}: bb{bb.id} invalid condbr target")
					}
				}
				Switch(_, cases, def) => {
					if def >= nbb {
						errs.append(f"{f.name}: bb{bb.id} invalid switch default")
					}
					for c in cases {
						if c.target >= nbb {
							errs.append(
								f"{f.name}: bb{bb.id} invalid switch case target"
							)
						}
					}
				}
				_ => void
			}
		}
	}

	return errs
}
