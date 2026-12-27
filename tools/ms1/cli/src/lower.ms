// AST + CheckedProgram -> typed SSA MIR lowerer (including match or-patterns,
// integer range patterns, f-strings, loops, structs/enums, and test harness).
import (
	Arg, BinOp, Expr, MatchArm, Stmt, UnaryOp from "./ast.ms",
	CheckedProgram from "./check.ms",
	MirBinOp, MirBlock, MirCmpOp, MirExtern, MirFunc, MirInst, MirModule, MirOp,
	MirParam, MirStructDef, MirTerm, MirTy, MirUnaryOp from "./mir.ms",
	DropSchedule from "./own.ms",
	LoadedProgram from "./project.ms",
	PrimKind from "./types.ms",
)

type LocalSlot {
	slot_val UInt32
	ty MirTy
}

type LoopCtx {
	cond_bb, exit_bb UInt32
}

type Lowerer {
	prog &LoadedProgram
	checked &CheckedProgram
	drops &DropSchedule
	mir MirModule = MirModule()
	struct_ids Map[String, UInt32] = Map[String, UInt32]()
	enum_ids Map[String, UInt32] = Map[String, UInt32]()
	enum_names List[String] = []
	enum_tags Map[String, UInt32] = Map[String, UInt32]()  // "Enum.Case" -> tag
	case_to_tag Map[String, UInt32] = Map[String, UInt32]()
	fn_rets Map[String, MirTy] = Map[String, MirTy]()
	extern_names Set[String] = Set[String]()
	cur_mod UInt32 = 0
	cur_fn MirFunc = MirFunc(name: "", params: [], ret: MirTy.MVoid)
	cur_bb UInt32 = 0
	terminated Bool = false
	locals List[Map[String, LocalSlot]] = []
	loops List[LoopCtx] = []
	consts Map[String, Int] = Map[String, Int]()
}

fn prim_to_mir(k PrimKind) MirTy {
	return match k {
		Void => MirTy.MVoid
		Bool => MirTy.MBool
		UInt | UInt8 | UInt16 | UInt32 | UInt64 => MirTy.MUInt
		Float | Float32 | Float64 => MirTy.MFloat
		String => MirTy.MStr
		Bytes => MirTy.MList
		_ => MirTy.MInt
	}
}

fn Lowerer.named_to_mir(nm &String) MirTy {
	sid := self.struct_ids.get(nm)
	if sid != null { return MirTy.MStruct(sid) }

	eid := self.enum_ids.get(nm)
	if eid != null { return MirTy.MEnum(eid) }

	return MirTy.MInt
}

fn Lowerer.ty_to_mir(ty_id UInt32) MirTy {
	d := self.checked.tys.get(ty_id)

	return match d {
		Prim(k) => prim_to_mir(k)
		Borrow(inner, _) => self.ty_to_mir(inner)
		ListTy(_) | SetTy(_) | MapTy(_, _) => MirTy.MList
		Named(_, nm, _) => self.named_to_mir(nm)
		Nullable(_) | Result(_) => MirTy.MEnum(0)
		_ => MirTy.MInt
	}
}

fn Lowerer.expr_mir_ty(id UInt32) MirTy {
	key := (self.cur_mod.to_uint64() << 32) | id.to_uint64()
	tid := self.checked.expr_tys.get(key)
	if tid == null { return MirTy.MInt }

	return self.ty_to_mir(tid)
}

fn var Lowerer.new_bb() UInt32 {
	id := self.cur_fn.blocks.length().to_uint32() or 0
	self.cur_fn.blocks.append(MirBlock(id: id))
	return id
}

fn var Lowerer.switch_bb(bb UInt32) Void {
	self.cur_bb = bb
	self.terminated = false
}

fn var Lowerer.emit(ty MirTy, op MirOp) UInt32 {
	v := self.cur_fn.next_val
	self.cur_fn.next_val += 1
	self.cur_fn.blocks[self.cur_bb.to_uint64()].insts.append(
		MirInst(res: v, ty: ty, op: op)
	)
	return v
}

fn var Lowerer.term(t MirTerm) Void {
	if self.terminated { return }

	self.cur_fn.blocks[self.cur_bb.to_uint64()].term = t
	self.terminated = true
}

fn var Lowerer.push_scope() Void {
	self.locals.append(Map[String, LocalSlot]())
}

fn var Lowerer.pop_scope() Void {
	if not self.locals.is_empty() { void self.locals.pop() }
}

fn var Lowerer.bind_local(name String, ty MirTy, val UInt32) Void {
	if self.locals.is_empty() { self.push_scope() }

	slot := self.emit(MirTy.MPtr, MirOp.Slot(ty.clone()))
	void self.emit(MirTy.MVoid, MirOp.Store(slot, val))
	self.locals[self.locals.length() - 1].add(name, LocalSlot(slot_val: slot, ty: ty))
}

fn Lowerer.lookup_local(name &String) LocalSlot? {
	var i = self.locals.length()

	while i > 0 {
		i -= 1

		found := self.locals[i].get(name)
		if found != null { return found.clone() }
	}

	return null
}

fn parse_int_text(raw &String) Int {
	clean := raw.replace("_", "")
	if clean.starts_with("0x") or clean.starts_with("0X") {
		return parse_radix(clean.slice(2, clean.length()), 16)
	}
	if clean.starts_with("0b") or clean.starts_with("0B") {
		return parse_radix(clean.slice(2, clean.length()), 2)
	}
	if clean.starts_with("0o") or clean.starts_with("0O") {
		return parse_radix(clean.slice(2, clean.length()), 8)
	}

	return clean.parse_int() or 0
}

fn parse_radix(s &String, base Int) Int {
	raw := s.view_bytes()
	var acc = 0

	for i in 0..raw.length() {
		b := raw[i]

		d := match b {
			b'0'..=b'9' => (b - b'0').to_int()
			b'a'..=b'f' => (b - b'a').to_int() + 10
			b'A'..=b'F' => (b - b'A').to_int() + 10
			_ => 0
		}

		acc = acc * base + d
	}

	return acc
}

export fn lower_program(
	prog &LoadedProgram, checked &CheckedProgram, drops &DropSchedule, test_mode Bool
) MirModule {
	var lo = Lowerer(prog: prog, checked: checked, drops: drops)

	// Pass 1: register structs, enums, function return types, externs
	for mi in 0..prog.modules.length() {
		env := checked.envs[mi]

		for ent in env.types.entries() {
			sid := lo.mir.structs.length().to_uint32() or 0
			lo.struct_ids.add(ent.key.clone(), sid)

			var fnames = List[String](reserve: ent.value.fields.length())
			var ftys = List[MirTy](reserve: ent.value.fields.length())

			for f in ent.value.fields {
				fnames.append(f.name.clone())
				ftys.append(lo.ty_to_mir(f.ty))
			}

			lo.mir.structs.append(MirStructDef(
				name: ent.key.clone(), field_names: fnames, field_tys: ftys
			))
		}

		for ent in env.enums.entries() {
			eid := lo.enum_ids.length().to_uint32() or 0
			lo.enum_ids.add(ent.key.clone(), eid)
			lo.enum_names.append(ent.key.clone())

			for c in ent.value.cases {
				lo.enum_tags.add(f"{ent.key}.{c.name}", c.tag)
				lo.case_to_tag.add(c.name.clone(), c.tag)
			}
		}

		for ent in env.fns.entries() {
			rty := lo.ty_to_mir(ent.value.ret_ty)
			lo.fn_rets.add(ent.key.clone(), rty.clone())

			if ent.value.is_extern {
				void lo.extern_names.add(ent.key.clone())

				ptys := ent.value.param_tys.map(pt => lo.ty_to_mir(pt))
				lo.mir.externs.append(
					MirExtern(
						name: ent.key.clone(), param_tys: ptys, ret: rty
					)
				)
			}
		}

		for ent in env.methods.entries() {
			lo.fn_rets.add(ent.key.clone(), lo.ty_to_mir(ent.value.ret_ty))
		}
	}

	// Pass 2: lower function, method, and test bodies
	var test_fns = List[String]()
	var has_user_main = false
	var user_main_ret = MirTy.MVoid

	for mod_id in prog.order {
		mi := mod_id.to_uint64()
		lo.cur_mod = mod_id

		m := prog.modules[mi]

		for d in m.decls {
			match d.kind {
				ConstDef(name, _, val, _) => lo.record_const(name, val)
				Fn(name, recv, _, _, _, _, _, params, _, body, _, is_ext) => {
					if is_ext or body.is_empty() { continue }

					fn_name := if recv.is_empty() { name.clone() } else { f"{recv}.{name}" }
					sig := if recv.is_empty() {
						checked.envs[mi].fns.get(name)
					} else {
						checked.envs[mi].methods.get(fn_name)
					}
					var rty = MirTy.MVoid
					if sig != null { rty = lo.ty_to_mir(sig.ret_ty) }

					var mparams = List[MirParam]()
					if not recv.is_empty() {
						mparams.append(
							MirParam(
								name: "self", ty: lo.named_to_mir(recv)
							)
						)
					}

					for i in 0..params.length() {
						var pty = MirTy.MInt
						if sig != null and i < sig.param_tys.length() {
							pty = lo.ty_to_mir(sig.param_tys[i])
						}
						mparams.append(MirParam(name: params[i].name.clone(), ty: pty))
					}

					var out_name = fn_name

					if out_name == "main" and mi == prog.entry_idx.to_uint64() {
						has_user_main = true
						user_main_ret = rty.clone()
						out_name = "ms_user_main"
					}
					lo.lower_fn(out_name, mparams, rty, body)
				}
				TestDef(_, body) => {
					if test_mode {
						tfn := f"ms_test_{test_fns.length()}"
						test_fns.append(tfn.clone())
						lo.lower_fn(tfn, [], MirTy.MVoid, body)
					}
				}
				_ => void
			}
		}
	}

	// Pass 3: synthesize `ms_entry() -> i64`
	lo.cur_fn = MirFunc(
		name: "ms_entry", params: [], ret: MirTy.MInt, is_entry: true, is_exported: true
	)

	entry_bb := lo.new_bb()
	lo.switch_bb(entry_bb)

	if test_mode {
		for tfn in test_fns {
			void lo.emit(MirTy.MVoid, MirOp.Call(tfn, []))
		}

		summary := lo.mir.intern_str(f"{test_fns.length()} tests, 0 failed")
		sv := lo.emit(MirTy.MStr, MirOp.ConstStr(summary))
		void lo.emit(MirTy.MVoid, MirOp.Print(sv))

		zero := lo.emit(MirTy.MInt, MirOp.ConstInt(0))
		lo.term(MirTerm.Ret(zero))
	} else if has_user_main {
		res := lo.emit(user_main_ret.clone(), MirOp.Call("ms_user_main", []))

		exit_val := match user_main_ret {
			MInt | MUInt => res
			_ => lo.emit(MirTy.MInt, MirOp.ConstInt(0))
		}

		lo.term(MirTerm.Ret(exit_val))
	} else {
		zero := lo.emit(MirTy.MInt, MirOp.ConstInt(0))
		lo.term(MirTerm.Ret(zero))
	}

	lo.mir.funcs.append(lo.cur_fn)
	return lo.mir
}

fn var Lowerer.lower_fn(
	name String, params List[MirParam], ret MirTy, body &List[Stmt]
) Void {
	self.cur_fn = MirFunc(name: name, params: params, ret: ret.clone())

	// Parameter SSA values are 0..params.length()-1
	self.cur_fn.next_val = self.cur_fn.params.length().to_uint32() or 0

	entry := self.new_bb()
	self.switch_bb(entry)
	self.locals = []
	self.loops = []
	self.push_scope()

	for i in 0..self.cur_fn.params.length() {
		p := self.cur_fn.params[i]
		pname := p.name.clone()
		pty := p.ty.clone()
		self.bind_local(pname, pty, i.to_uint32() or 0)
	}

	self.lower_stmts(body)

	if not self.terminated {
		match ret {
			MVoid => self.term(MirTerm.Ret(null))
			_ => {
				z := self.emit(ret, MirOp.ConstInt(0))
				self.term(MirTerm.Ret(z))
			}
		}
	}

	self.pop_scope()
	self.mir.funcs.append(self.cur_fn.clone())
}

fn var Lowerer.lower_stmts(stmts &List[Stmt]) Void {
	for s in stmts {
		if self.terminated { break }

		self.lower_stmt(s)
	}
}

fn var Lowerer.lower_stmt(s &Stmt) Void {
	match s.kind {
		Bind(name, _, value, _) => {
			v := self.lower_expr(value)
			vty := self.val_ty(v)
			if name != "_" { self.bind_local(name.clone(), vty, v) }
		}
		Destructure(names, value, _) => {
			v := self.lower_expr(value)

			for i in 0..names.length() {
				if names[i] != "_" {
					fv := self.emit(MirTy.MInt, MirOp.StructGet(v, i.to_uint32() or 0))
					self.bind_local(names[i].clone(), MirTy.MInt, fv)
				}
			}
		}
		Assign(target, op, value) => self.lower_assign(target, op, value)
		ExprStmt(e, _) => { void self.lower_expr(e) }
		Return(val) => {
			if val != null {
				rv := self.lower_expr(val)
				self.term(MirTerm.Ret(rv))
			} else {
				self.term(MirTerm.Ret(null))
			}
		}
		IfStmt(cond, bind_name, then_b, else_b) => {
			cv := self.lower_expr(cond)
			then_bb := self.new_bb()
			else_bb := self.new_bb()
			join_bb := self.new_bb()
			self.term(MirTerm.CondBr(cv, then_bb, else_bb))
			self.switch_bb(then_bb)
			self.push_scope()
			if not bind_name.is_empty() and bind_name != "_" {
				self.bind_local(bind_name.clone(), self.val_ty(cv), cv)
			}
			self.lower_stmts(then_b)
			self.pop_scope()
			if not self.terminated { self.term(MirTerm.Br(join_bb)) }
			self.switch_bb(else_bb)
			self.push_scope()
			self.lower_stmts(else_b)
			self.pop_scope()
			if not self.terminated { self.term(MirTerm.Br(join_bb)) }
			self.switch_bb(join_bb)
		}
		WhileStmt(cond, body) => {
			cond_bb := self.new_bb()
			body_bb := self.new_bb()
			exit_bb := self.new_bb()
			self.term(MirTerm.Br(cond_bb))
			self.switch_bb(cond_bb)

			cv := self.lower_expr(cond)
			self.term(MirTerm.CondBr(cv, body_bb, exit_bb))
			self.loops.append(LoopCtx(cond_bb: cond_bb, exit_bb: exit_bb))
			self.switch_bb(body_bb)
			self.push_scope()
			self.lower_stmts(body)
			self.pop_scope()
			if not self.terminated { self.term(MirTerm.Br(cond_bb)) }
			void self.loops.pop()
			self.switch_bb(exit_bb)
		}
		ForStmt(v1, _, iter, body) => self.lower_for_stmt(v1, iter, body)
		BreakStmt => {
			if not self.loops.is_empty() {
				self.term(MirTerm.Br(self.loops[self.loops.length() - 1].exit_bb))
			}
		}
		ContinueStmt => {
			if not self.loops.is_empty() {
				self.term(MirTerm.Br(self.loops[self.loops.length() - 1].cond_bb))
			}
		}
	}
}

fn var Lowerer.record_const(name &String, val &Expr) Void {
	match val.kind {
		IntLit(raw) => self.consts.add(name.clone(), parse_int_text(raw))
		_ => void
	}
}

fn var Lowerer.lower_assign(target &Expr, op BinOp?, value &Expr) Void {
	rhs := self.lower_expr(value)

	match target.kind {
		Name(nm) => {
			loc := self.lookup_local(nm)

			if loc != null {
				var final_val = rhs

				if op != null {
					cur := self.emit(loc.ty.clone(), MirOp.Load(loc.slot_val))
					final_val = self.emit_bin(op, cur, rhs, loc.ty.clone())
				}

				void self.emit(MirTy.MVoid, MirOp.Store(loc.slot_val, final_val))
			}
		}
		Member(obj, field) => {
			ov := self.lower_expr(obj)
			hit := self.struct_field_info(self.val_ty(ov), field)
			var final_val = rhs

			if op != null {
				cur := self.emit(hit.ty.clone(), MirOp.StructGet(ov, hit.idx))
				final_val = self.emit_bin(op, cur, rhs, hit.ty)
			}

			void self.emit(MirTy.MVoid, MirOp.StructSet(ov, hit.idx, final_val))
		}
		_ => void
	}
}

fn var Lowerer.lower_for_stmt(v1 &String, iter &Expr, body &List[Stmt]) Void {
	match iter.kind {
		Binary(op, lo_e, hi_e) => {
			if op == BinOp.Range or op == BinOp.RangeInc {
				lo_v := self.lower_expr(lo_e)
				hi_v := self.lower_expr(hi_e)
				idx_slot := self.emit(MirTy.MPtr, MirOp.Slot(MirTy.MInt))
				void self.emit(MirTy.MVoid, MirOp.Store(idx_slot, lo_v))

				cond_bb := self.new_bb()
				body_bb := self.new_bb()
				step_bb := self.new_bb()
				exit_bb := self.new_bb()
				self.term(MirTerm.Br(cond_bb))
				self.switch_bb(cond_bb)

				cur := self.emit(MirTy.MInt, MirOp.Load(idx_slot))
				cmp_op := if op == BinOp.RangeInc { MirCmpOp.Le } else { MirCmpOp.Lt }
				c := self.emit(MirTy.MBool, MirOp.Cmp(cmp_op, cur, hi_v))
				self.term(MirTerm.CondBr(c, body_bb, exit_bb))
				self.loops.append(LoopCtx(cond_bb: step_bb, exit_bb: exit_bb))
				self.switch_bb(body_bb)
				self.push_scope()
				if v1 != "_" { self.bind_local(v1.clone(), MirTy.MInt, cur) }
				self.lower_stmts(body)
				self.pop_scope()
				if not self.terminated { self.term(MirTerm.Br(step_bb)) }
				void self.loops.pop()
				self.switch_bb(step_bb)

				c2 := self.emit(MirTy.MInt, MirOp.Load(idx_slot))
				one := self.emit(MirTy.MInt, MirOp.ConstInt(1))
				nxt := self.emit(MirTy.MInt, MirOp.Bin(MirBinOp.Add, c2, one))
				void self.emit(MirTy.MVoid, MirOp.Store(idx_slot, nxt))
				self.term(MirTerm.Br(cond_bb))
				self.switch_bb(exit_bb)
				return
			}
		}
		_ => void
	}

	// List iteration: `for x in xs`
	list_v := self.lower_expr(iter)
	len_v := self.emit(MirTy.MInt, MirOp.ListLen(list_v))
	idx_slot := self.emit(MirTy.MPtr, MirOp.Slot(MirTy.MInt))
	zero := self.emit(MirTy.MInt, MirOp.ConstInt(0))
	void self.emit(MirTy.MVoid, MirOp.Store(idx_slot, zero))

	cond_bb := self.new_bb()
	body_bb := self.new_bb()
	step_bb := self.new_bb()
	exit_bb := self.new_bb()
	self.term(MirTerm.Br(cond_bb))
	self.switch_bb(cond_bb)

	cur := self.emit(MirTy.MInt, MirOp.Load(idx_slot))
	c := self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Lt, cur, len_v))
	self.term(MirTerm.CondBr(c, body_bb, exit_bb))
	self.loops.append(LoopCtx(cond_bb: step_bb, exit_bb: exit_bb))
	self.switch_bb(body_bb)
	self.push_scope()

	elem := self.emit(MirTy.MInt, MirOp.ListGet(list_v, cur))
	if v1 != "_" { self.bind_local(v1.clone(), MirTy.MInt, elem) }
	self.lower_stmts(body)
	self.pop_scope()
	if not self.terminated { self.term(MirTerm.Br(step_bb)) }
	void self.loops.pop()
	self.switch_bb(step_bb)

	c2 := self.emit(MirTy.MInt, MirOp.Load(idx_slot))
	one := self.emit(MirTy.MInt, MirOp.ConstInt(1))
	nxt := self.emit(MirTy.MInt, MirOp.Bin(MirBinOp.Add, c2, one))
	void self.emit(MirTy.MVoid, MirOp.Store(idx_slot, nxt))
	self.term(MirTerm.Br(cond_bb))
	self.switch_bb(exit_bb)
}

fn var Lowerer.emit_length_call(ov UInt32, oty MirTy) UInt32 {
	return match oty {
		MStr => self.emit(MirTy.MUInt, MirOp.StrLen(ov))
		_ => self.emit(MirTy.MUInt, MirOp.ListLen(ov))
	}
}

fn Lowerer.val_ty(v UInt32) MirTy {
	if v.to_uint64() < self.cur_fn.params.length() {
		return self.cur_fn.params[v.to_uint64()].ty.clone()
	}

	for bb in self.cur_fn.blocks {
		for inst in bb.insts {
			if inst.res == v { return inst.ty.clone() }
		}
	}
	return MirTy.MInt
}

fn var Lowerer.emit_bin(op BinOp, l, r UInt32, ty MirTy) UInt32 {
	match op {
		Add => {
			if ty == MirTy.MStr { return self.emit(MirTy.MStr, MirOp.StrConcat(l, r)) }
			return self.emit(ty, MirOp.Bin(MirBinOp.Add, l, r))
		}
		Sub => return self.emit(ty, MirOp.Bin(MirBinOp.Sub, l, r))
		Mul => return self.emit(ty, MirOp.Bin(MirBinOp.Mul, l, r))
		Div => return self.emit(ty, MirOp.Bin(MirBinOp.Div, l, r))
		Rem => return self.emit(ty, MirOp.Bin(MirBinOp.Rem, l, r))
		BitAnd => return self.emit(ty, MirOp.Bin(MirBinOp.BitAnd, l, r))
		BitOr => return self.emit(ty, MirOp.Bin(MirBinOp.BitOr, l, r))
		BitXor => return self.emit(ty, MirOp.Bin(MirBinOp.BitXor, l, r))
		Shl => return self.emit(ty, MirOp.Bin(MirBinOp.Shl, l, r))
		Shr => return self.emit(ty, MirOp.Bin(MirBinOp.Shr, l, r))
		Ushr => return self.emit(ty, MirOp.Bin(MirBinOp.Ushr, l, r))
		Eq => {
			if self.val_ty(l) == MirTy.MStr {
				return self.emit(MirTy.MBool, MirOp.StrEq(l, r))
			}
			return self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Eq, l, r))
		}
		Ne => {
			if self.val_ty(l) == MirTy.MStr {
				eq := self.emit(MirTy.MBool, MirOp.StrEq(l, r))
				return self.emit(MirTy.MBool, MirOp.Unary(MirUnaryOp.Not, eq))
			}

			return self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Ne, l, r))
		}
		Lt => return self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Lt, l, r))
		Le => return self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Le, l, r))
		Gt => return self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Gt, l, r))
		Ge => return self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Ge, l, r))
		And => return self.emit(MirTy.MBool, MirOp.Bin(MirBinOp.BitAnd, l, r))
		Or => return self.emit(MirTy.MBool, MirOp.Bin(MirBinOp.BitOr, l, r))
		_ => return l
	}
}

fn var Lowerer.lower_expr(e &Expr) UInt32 {
	return match e.kind {
		IntLit(raw) => self.emit(MirTy.MInt, MirOp.ConstInt(parse_int_text(raw)))
		ByteLit(b) => self.emit(MirTy.MInt, MirOp.ConstInt(b.to_int()))
		FloatLit(raw) => self.emit(
			MirTy.MFloat, MirOp.ConstFloat(raw.parse_float() or 0.0)
		)
		BoolLit(b) => self.emit(MirTy.MBool, MirOp.ConstBool(b))
		VoidLit | NullLit => self.emit(MirTy.MInt, MirOp.ConstInt(0))
		StrLit(s) => {
			sid := self.mir.intern_str(s)
			self.emit(MirTy.MStr, MirOp.ConstStr(sid))
		}
		FStr(parts, exprs) => {
			var acc = self.emit(
				MirTy.MStr, MirOp.ConstStr(self.mir.intern_str(parts[0]))
			)

			for i in 0..exprs.length() {
				ev := self.lower_expr(exprs[i])
				ev_ty := self.val_ty(ev)
				sv := self.ensure_str(ev, ev_ty)
				acc = self.emit(MirTy.MStr, MirOp.StrConcat(acc, sv))

				if i + 1 < parts.length() and not parts[i + 1].is_empty() {
					pv := self.emit(
						MirTy.MStr, MirOp.ConstStr(self.mir.intern_str(parts[i + 1]))
					)
					acc = self.emit(MirTy.MStr, MirOp.StrConcat(acc, pv))
				}
			}
			acc
		}
		SelfRef => {
			loc := self.lookup_local("self")
			if loc != null {
				return self.emit(loc.ty.clone(), MirOp.Load(loc.slot_val))
			}
			self.emit(MirTy.MInt, MirOp.ConstInt(0))
		}
		Name(nm) => self.lower_name_expr(nm)
		Unary(op, operand) => self.lower_unary_expr(op, operand)
		Binary(op, left, right) => {
			lv := self.lower_expr(left)
			rv := self.lower_expr(right)
			self.emit_bin(op, lv, rv, self.val_ty(lv))
		}
		ListLit(items) => {
			var ivs = List[UInt32](reserve: items.length())
			for it in items { ivs.append(self.lower_expr(it)) }
			self.emit(MirTy.MList, MirOp.ListNew(MirTy.MInt, ivs))
		}
		Index(obj, idx) => {
			ov := self.lower_expr(obj)
			iv := self.lower_expr(idx)
			self.emit(MirTy.MInt, MirOp.ListGet(ov, iv))
		}
		Member(obj, field) => self.lower_member_expr(obj, field)
		Call(callee, _, args) => self.lower_call(callee, args)
		IfExpr(cond, bind_name, then_b, else_b) => {
			res_ty := self.expr_mir_ty(e.id)
			res_slot := self.emit(MirTy.MPtr, MirOp.Slot(res_ty.clone()))
			cv := self.lower_expr(cond)
			then_bb := self.new_bb()
			else_bb := self.new_bb()
			join_bb := self.new_bb()
			self.term(MirTerm.CondBr(cv, then_bb, else_bb))
			self.switch_bb(then_bb)
			self.push_scope()
			if not bind_name.is_empty() and bind_name != "_" {
				self.bind_local(bind_name.clone(), self.val_ty(cv), cv)
			}

			tv := self.lower_block_value(then_b)
			self.pop_scope()

			if not self.terminated {
				void self.emit(MirTy.MVoid, MirOp.Store(res_slot, tv))
				self.term(MirTerm.Br(join_bb))
			}

			self.switch_bb(else_bb)
			self.push_scope()

			ev := self.lower_block_value(else_b)
			self.pop_scope()

			if not self.terminated {
				void self.emit(MirTy.MVoid, MirOp.Store(res_slot, ev))
				self.term(MirTerm.Br(join_bb))
			}

			self.switch_bb(join_bb)
			self.emit(res_ty, MirOp.Load(res_slot))
		}
		MatchExpr(scrut, arms) => self.lower_match(scrut, arms)
		_ => self.emit(MirTy.MInt, MirOp.ConstInt(0))
	}
}

fn var Lowerer.ensure_str(v UInt32, ty MirTy) UInt32 {
	return match ty {
		MStr => v
		_ => self.emit(MirTy.MStr, MirOp.ToStr(v, ty))
	}
}

type FieldHit {
	idx UInt32
	ty MirTy
}

fn Lowerer.struct_field_info(ty MirTy, field &String) FieldHit {
	sid := match ty {
		MStruct(id) => id
		_ => return FieldHit(idx: 0, ty: MirTy.MInt)
	}

	sd := self.mir.structs[sid.to_uint64()]
	for i in 0..sd.field_names.length() {
		if sd.field_names[i] == field {
			return FieldHit(idx: i.to_uint32() or 0, ty: sd.field_tys[i].clone())
		}
	}
	return FieldHit(idx: 0, ty: MirTy.MInt)
}

fn Lowerer.recv_type_name(ty MirTy) String {
	return match ty {
		MStruct(sid) => self.mir.structs[sid.to_uint64()].name.clone()
		MEnum(eid) => if eid.to_uint64() < self.enum_names.length() {
			self.enum_names[eid.to_uint64()].clone()
		} else {
			""
		}
		_ => ""
	}
}

fn var Lowerer.lower_name_expr(nm &String) UInt32 {
	loc := self.lookup_local(nm)
	if loc != null { return self.emit(loc.ty.clone(), MirOp.Load(loc.slot_val)) }

	cv := self.consts.get(nm)
	if cv != null { return self.emit(MirTy.MInt, MirOp.ConstInt(cv)) }

	ctag := self.case_to_tag.get(nm)
	if ctag != null { return self.emit(MirTy.MInt, MirOp.ConstInt(ctag.to_int())) }

	return self.emit(MirTy.MInt, MirOp.ConstInt(0))
}

fn var Lowerer.lower_unary_expr(op UnaryOp, operand &Expr) UInt32 {
	ov := self.lower_expr(operand)
	oty := self.val_ty(ov)

	return match op {
		Neg => self.emit(oty, MirOp.Unary(MirUnaryOp.Neg, ov))
		Not => self.emit(MirTy.MBool, MirOp.Unary(MirUnaryOp.Not, ov))
		BitNot => self.emit(oty, MirOp.Unary(MirUnaryOp.BitNot, ov))
		Try => ov
	}
}

fn var Lowerer.lower_member_expr(obj &Expr, field &String) UInt32 {
	match obj.kind {
		Name(en) => {
			etag := self.enum_tags.get(f"{en}.{field}")
			if etag != null {
				return self.emit(MirTy.MInt, MirOp.ConstInt(etag.to_int()))
			}
		}
		_ => void
	}

	ov := self.lower_expr(obj)
	hit := self.struct_field_info(self.val_ty(ov), field)
	return self.emit(hit.ty, MirOp.StructGet(ov, hit.idx))
}

fn var Lowerer.lower_block_value(stmts &List[Stmt]) UInt32 {
	if stmts.is_empty() { return self.emit(MirTy.MInt, MirOp.ConstInt(0)) }

	for i in 0..(stmts.length() - 1) {
		if self.terminated { return self.emit(MirTy.MInt, MirOp.ConstInt(0)) }

		self.lower_stmt(stmts[i])
	}

	last := stmts[stmts.length() - 1]

	return match last.kind {
		ExprStmt(e, _) => self.lower_expr(e)
		_ => {
			self.lower_stmt(last)
			self.emit(MirTy.MInt, MirOp.ConstInt(0))
		}
	}
}

fn var Lowerer.lower_call(callee &Expr, args &List[Arg]) UInt32 {
	match callee.kind {
		Name(nm) => {
			if nm == "print" {
				if not args.is_empty() {
					av := self.lower_expr(args[0].value)
					aty := self.val_ty(av)
					sv := if aty == MirTy.MStr {
						av
					} else {
						self.emit(MirTy.MStr, MirOp.ToStr(av, aty))
					}
					void self.emit(MirTy.MVoid, MirOp.Print(sv))
				}

				return self.emit(MirTy.MVoid, MirOp.ConstVoid)
			}

			if nm == "args" {
				return self.emit(MirTy.MList, MirOp.HostArgs(1))
			}

			if nm == "expect_equal" and args.length() >= 2 {
				lv := self.lower_expr(args[0].value)
				rv := self.lower_expr(args[1].value)
				eq := self.emit_bin(BinOp.Eq, lv, rv, MirTy.MBool)
				ok_bb := self.new_bb()
				fail_bb := self.new_bb()
				self.term(MirTerm.CondBr(eq, ok_bb, fail_bb))
				self.switch_bb(fail_bb)
				self.term(MirTerm.Fault("expect_equal failed"))
				self.switch_bb(ok_bb)
				return self.emit(MirTy.MVoid, MirOp.ConstVoid)
			}

			if nm == "expect_true" and args.length() >= 1 {
				cv := self.lower_expr(args[0].value)
				ok_bb := self.new_bb()
				fail_bb := self.new_bb()
				self.term(MirTerm.CondBr(cv, ok_bb, fail_bb))
				self.switch_bb(fail_bb)
				self.term(MirTerm.Fault("expect_true failed"))
				self.switch_bb(ok_bb)
				return self.emit(MirTy.MVoid, MirOp.ConstVoid)
			}

			var avs = List[UInt32](reserve: args.length())
			for a in args { avs.append(self.lower_expr(a.value)) }

			sid := self.struct_ids.get(nm)

			if sid != null {
				sd := self.mir.structs[sid.to_uint64()]
				nfields := sd.field_names.length()
				var ordered = List[UInt32](reserve: nfields)
				var has_named = false
				for a in args {
					if not a.label.is_empty() { has_named = true }
				}

				if has_named {
					for fi in 0..nfields {
						fname := sd.field_names[fi].clone()
						var found UInt32? = null

						for ai in 0..args.length() {
							if args[ai].label == fname {
								found = avs[ai]
								break
							}
						}

						fv := found

						if fv != null {
							ordered.append(fv)
						} else {
							ordered.append(self.emit(MirTy.MInt, MirOp.ConstInt(0)))
						}
					}

					return self.emit(MirTy.MStruct(sid), MirOp.StructNew(sid, ordered))
				}

				return self.emit(MirTy.MStruct(sid), MirOp.StructNew(sid, avs))
			}

			rty := self.fn_rets.get(nm) or MirTy.MInt
			if self.extern_names.contains(nm) {
				return self.emit(rty, MirOp.ExternCall(nm.clone(), avs))
			}

			return self.emit(rty, MirOp.Call(nm.clone(), avs))
		}
		Member(obj, mname) => {
			if mname == "length" and args.is_empty() {
				ov := self.lower_expr(obj)
				return self.emit_length_call(ov, self.val_ty(ov))
			}

			if mname == "append" and args.length() == 1 {
				ov := self.lower_expr(obj)
				vv := self.lower_expr(args[0].value)
				return self.emit(MirTy.MVoid, MirOp.ListAppend(ov, vv))
			}

			if mname == "to_string" and args.is_empty() {
				ov := self.lower_expr(obj)
				return self.emit(MirTy.MStr, MirOp.ToStr(ov, self.val_ty(ov)))
			}

			if mname == "clone" and args.is_empty() {
				return self.lower_expr(obj)
			}

			ov := self.lower_expr(obj)
			rname := self.recv_type_name(self.val_ty(ov))
			full := if rname.is_empty() { mname.clone() } else { f"{rname}.{mname}" }
			rty := self.fn_rets.get(full) or MirTy.MInt
			var avs = [ov]
			for a in args { avs.append(self.lower_expr(a.value)) }
			return self.emit(rty, MirOp.Call(full, avs))
		}
		_ => return self.emit(MirTy.MInt, MirOp.ConstInt(0))
	}
}

fn var Lowerer.lower_match(scrut &Expr, arms &List[MatchArm]) UInt32 {
	sv := self.lower_expr(scrut)
	sty := self.val_ty(sv)
	res_slot := self.emit(MirTy.MPtr, MirOp.Slot(MirTy.MInt))
	join_bb := self.new_bb()
	var arm_bbs = List[UInt32](reserve: arms.length())
	for _a in arms { arm_bbs.append(self.new_bb()) }

	// Emit dispatch checks (supporting | or-patterns and .. / ..= integer ranges)
	for i in 0..arms.length() {
		arm := arms[i]
		hit_bb := arm_bbs[i]

		if i + 1 == arms.length() or (arm.pats.length() == 1 and arm.pats[0].is_wild) {
			self.term(MirTerm.Br(hit_bb))
			break
		}

		for pat in arm.pats {
			next_bb := self.new_bb()
			pexpr := pat.expr
			pend := pat.range_end

			if pend != null and pexpr != null {
				lo := self.lower_expr(pexpr)
				hi := self.lower_expr(pend)
				ge := self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Ge, sv, lo))
				hi_bb := self.new_bb()
				self.term(MirTerm.CondBr(ge, hi_bb, next_bb))
				self.switch_bb(hi_bb)

				hi_op := if pat.range_inc { MirCmpOp.Le } else { MirCmpOp.Lt }
				le := self.emit(MirTy.MBool, MirOp.Cmp(hi_op, sv, hi))
				self.term(MirTerm.CondBr(le, hit_bb, next_bb))
			} else if pexpr != null {
				pv := self.lower_expr(pexpr)
				eq := if sty == MirTy.MStr {
					self.emit(MirTy.MBool, MirOp.StrEq(sv, pv))
				} else {
					self.emit(MirTy.MBool, MirOp.Cmp(MirCmpOp.Eq, sv, pv))
				}
				self.term(MirTerm.CondBr(eq, hit_bb, next_bb))
			} else {
				self.term(MirTerm.Br(hit_bb))
			}

			self.switch_bb(next_bb)
		}
	}

	if not self.terminated { self.term(MirTerm.Br(join_bb)) }

	var res_ty = MirTy.MInt

	for i in 0..arms.length() {
		arm := arms[i]
		self.switch_bb(arm_bbs[i])
		self.push_scope()
		self.lower_stmts(arm.body)

		av_expr := arm.value

		if not self.terminated and av_expr != null {
			av := self.lower_expr(av_expr)
			res_ty = self.val_ty(av)
			void self.emit(MirTy.MVoid, MirOp.Store(res_slot, av))
		}

		self.pop_scope()
		if not self.terminated { self.term(MirTerm.Br(join_bb)) }
	}

	self.switch_bb(join_bb)
	return self.emit(res_ty, MirOp.Load(res_slot))
}
