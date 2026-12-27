// Multi-module type checker, generic inference, method resolution, and match checking.
import (
	Arg, BinOp, Decl, Expr, MatchArm, Stmt, TypeRef, UnaryOp from "./ast.ms",
	DiagBag, Span from "./diag.ms",
	LoadedProgram from "./project.ms",
	PrimKind, TyData, TyTable, new_ty_table from "./types.ms",
)

export type FnSig {
	mod_idx UInt32
	name, receiver String
	recv_var Bool
	param_names List[String]
	param_tys List[UInt32]
	ret_ty UInt32
	is_extern, is_export Bool
}

export type FieldInfo {
	name String
	ty UInt32
	has_default Bool
}

export type TypeInfo {
	mod_idx UInt32
	name String
	tparams List[String]
	fields List[FieldInfo]
	is_extern, is_export Bool
}

export type CaseInfo {
	name String
	tag UInt32
	fields List[FieldInfo]
}

export type EnumInfo {
	mod_idx UInt32
	name String
	tparams List[String]
	cases List[CaseInfo]
	is_export Bool
}

export type LocalVar {
	name String
	ty UInt32
	is_var, is_borrowed Bool
	span Span
}

export type ModuleEnv {
	types Map[String, TypeInfo] = Map[String, TypeInfo]()
	enums Map[String, EnumInfo] = Map[String, EnumInfo]()
	ifaces Map[String, List[String]] = Map[String, List[String]]()
	fns Map[String, FnSig] = Map[String, FnSig]()
	methods Map[String, FnSig] = Map[String, FnSig]()  // key: "Type.method"
	consts Map[String, UInt32] = Map[String, UInt32]()
	imports Map[String, UInt32] = Map[String, UInt32]()  // local name -> source mod_idx
	import_orig Map[String, String] = Map[String, String]()  // local alias -> orig name
}

export type CheckedProgram {
	tys TyTable
	envs List[ModuleEnv]
	expr_tys Map[UInt64, UInt32]
}

fn node_key(mod_idx, id UInt32) UInt64 {
	return (mod_idx.to_uint64() << 32) | id.to_uint64()
}

type Checker {
	prog &LoadedProgram
	tys TyTable
	envs List[ModuleEnv]
	expr_tys Map[UInt64, UInt32] = Map[UInt64, UInt32]()
	cur_mod, cur_ret, cur_self UInt32 = 0
	scopes List[Map[String, LocalVar]] = []
	tparams Set[String] = Set[String]()
	diags DiagBag = DiagBag()
}

fn var Checker.push_scope() Void {
	self.scopes.append(Map[String, LocalVar]())
}

fn var Checker.pop_scope() Void {
	if not self.scopes.is_empty() { void self.scopes.pop() }
}

fn var Checker.define(v LocalVar) Void {
	if self.scopes.is_empty() { self.push_scope() }
	self.scopes[self.scopes.length() - 1].add(v.name.clone(), v)
}

fn Checker.lookup_local(name &String) LocalVar? {
	var i = self.scopes.length()

	while i > 0 {
		i -= 1

		found := self.scopes[i].get(name)
		if found != null { return found.clone() }
	}

	return null
}

fn var Checker.set_expr_ty(id, ty UInt32) UInt32 {
	self.expr_tys.add(node_key(self.cur_mod, id), ty)
	return ty
}

fn var Checker.resolve_type_ref(tr &TypeRef) UInt32 {
	return match tr.kind {
		Borrow(inner, is_v) => {
			it := self.resolve_type_ref(inner)
			self.tys.add(TyData.Borrow(it, is_v))
		}
		Nullable(inner) => {
			it := self.resolve_type_ref(inner)
			self.tys.add(TyData.Nullable(it))
		}
		Result(inner) => {
			it := self.resolve_type_ref(inner)
			self.tys.add(TyData.Result(it))
		}
		Array(elem, sz) => {
			et := self.resolve_type_ref(elem)
			self.tys.add(TyData.ArrayTy(et, sz))
		}
		FnType(ps, rt) => {
			var pts = List[UInt32](reserve: ps.length())
			for p in ps { pts.append(self.resolve_type_ref(p)) }

			r := self.resolve_type_ref(rt)
			self.tys.add(TyData.FnTy(pts, r))
		}
		Union(parts) => {
			var pts = List[UInt32](reserve: parts.length())
			for p in parts { pts.append(self.resolve_type_ref(p)) }
			self.tys.add(TyData.UnionTy(pts))
		}
		Named(name, args) => {
			if self.tparams.contains(name) {
				return self.tys.add(TyData.TypeParam(name.clone()))
			}

			bi := self.tys.builtin_by_name(name)
			if bi != null { return bi }

			var rargs = List[UInt32](reserve: args.length())
			for a in args { rargs.append(self.resolve_type_ref(a)) }
			if name == "List" and rargs.length() == 1 {
				return self.tys.add(TyData.ListTy(rargs[0]))
			}
			if name == "Map" and rargs.length() == 2 {
				return self.tys.add(TyData.MapTy(rargs[0], rargs[1]))
			}
			if name == "Set" and rargs.length() == 1 {
				return self.tys.add(TyData.SetTy(rargs[0]))
			}
			if name == "Nullable" and rargs.length() == 1 {
				return self.tys.add(TyData.Nullable(rargs[0]))
			}
			if name == "Result" and rargs.length() == 1 {
				return self.tys.add(TyData.Result(rargs[0]))
			}

			mod_idx := self.find_type_module(name)
			if mod_idx != null {
				return self.tys.add(TyData.Named(mod_idx, name.clone(), rargs))
			}
			self.tys.add(TyData.Named(self.cur_mod, name.clone(), rargs))
		}
	}
}

fn Checker.find_type_module(name &String) UInt32? {
	env := self.envs[self.cur_mod.to_uint64()]
	if env.types.contains(
		name
	) or env.enums.contains(name) or env.ifaces.contains(name) {
		return self.cur_mod
	}

	src := env.imports.get(name)
	if src != null { return src }

	return null
}

fn Checker.lookup_fn(name &String) FnSig? {
	env := self.envs[self.cur_mod.to_uint64()]
	local_fn := env.fns.get(name)
	if local_fn != null { return local_fn.clone() }

	src_mod := env.imports.get(name)

	if src_mod != null {
		orig := env.import_orig.get(name) or name
		found := self.envs[src_mod.to_uint64()].fns.get(orig)
		if found != null { return found.clone() }
	}

	return null
}

fn Checker.lookup_method(ty_name, mname &String) FnSig? {
	key := f"{ty_name}.{mname}"
	env := self.envs[self.cur_mod.to_uint64()]
	m := env.methods.get(key)
	if m != null { return m.clone() }

	for e in self.envs {
		found := e.methods.get(key)
		if found != null { return found.clone() }
	}

	return null
}

fn Checker.lookup_enum(name &String) EnumInfo? {
	env := self.envs[self.cur_mod.to_uint64()]
	e := env.enums.get(name)
	if e != null { return e.clone() }

	src := env.imports.get(name)

	if src != null {
		orig := env.import_orig.get(name) or name
		found := self.envs[src.to_uint64()].enums.get(orig)
		if found != null { return found.clone() }
	}

	return null
}

fn Checker.lookup_type_info(name &String) TypeInfo? {
	env := self.envs[self.cur_mod.to_uint64()]
	t := env.types.get(name)
	if t != null { return t.clone() }

	src := env.imports.get(name)

	if src != null {
		orig := env.import_orig.get(name) or name
		found := self.envs[src.to_uint64()].types.get(orig)
		if found != null { return found.clone() }
	}

	return null
}

export fn check_program(prog &LoadedProgram, var diags &DiagBag) CheckedProgram {
	var envs = List[ModuleEnv](reserve: prog.modules.length())
	for _i in 0..prog.modules.length() { envs.append(ModuleEnv()) }

	var ck = Checker(prog: prog, tys: new_ty_table(), envs: envs)

	// Build path -> module index map
	var path_idx = Map[String, UInt32]()
	path_idx.reserve(prog.modules.length())
	for i in 0..prog.modules.length() {
		path_idx.add(prog.modules[i].path.clone(), i.to_uint32() or 0)
	}

	// Pass 1: register declarations and imports
	for mi in 0..prog.modules.length() {
		ck.cur_mod = mi.to_uint32() or 0

		m := prog.modules[mi]

		for imp in m.imports {
			// Match resolved module index if loaded
			for tj in 0..prog.modules.length() {
				tp := prog.modules[tj].path

				if tp.ends_with(imp.path.replace("@std/", "").replace("./", "")) {
					tidx := tj.to_uint32() or 0

					for item in imp.items {
						local_nm := if item.alias.is_empty() { item.name.clone() } else { item.alias.clone() }
						ck.record_import(mi, local_nm, item.name.clone(), tidx)
					}

					break
				}
			}
		}

		for d in m.decls {
			ck.register_decl(mi, d)
		}
	}

	// Pass 2: resolve signatures & fields
	for mi in 0..prog.modules.length() {
		ck.cur_mod = mi.to_uint32() or 0
		for d in prog.modules[mi].decls {
			ck.resolve_decl_sig(mi, d)
		}
	}

	// Pass 3: check bodies in topological order
	for mod_id in prog.order {
		mi := mod_id.to_uint64()
		ck.cur_mod = mod_id
		for d in prog.modules[mi].decls {
			ck.check_decl_body(d)
		}
	}

	diags.items.extend(ck.diags.items)
	return CheckedProgram(tys: ck.tys, envs: ck.envs, expr_tys: ck.expr_tys)
}

fn var Checker.record_import(mi UInt, local_nm, orig_nm String, tidx UInt32) Void {
	self.envs[mi].imports.add(local_nm.clone(), tidx)
	self.envs[mi].import_orig.add(local_nm, orig_nm)
}

fn var Checker.register_decl(mi UInt, d &Decl) Void {
	mid := mi.to_uint32() or 0

	match d.kind {
		TypeDef(name, tps, _, is_exp, is_ext, _) => {
			tp_names := tps.map(tp => tp.name.clone())
			self.envs[mi].types.add(
				name.clone(),
				TypeInfo(
					mod_idx: mid, name: name.clone(), tparams: tp_names, fields: [],
					is_extern: is_ext, is_export: is_exp
				),
			)
		}
		EnumDef(name, tps, _, is_exp, _) => {
			tp_names := tps.map(tp => tp.name.clone())
			self.envs[mi].enums.add(
				name.clone(),
				EnumInfo(
					mod_idx: mid, name: name.clone(), tparams: tp_names, cases: [],
					is_export: is_exp
				),
			)
		}
		InterfaceDef(name, _, methods, _) => {
			mnames := methods.map(m => m.name.clone())
			self.envs[mi].ifaces.add(name.clone(), mnames)
		}
		Fn(name, recv, _, rvar, _, _, _, _, _, _, is_exp, is_ext) => {
			sig := FnSig(
				mod_idx: mid, name: name.clone(), receiver: recv.clone(),
				recv_var: rvar, param_names: [], param_tys: [], ret_ty: self.tys.t_void,
				is_extern: is_ext, is_export: is_exp
			)

			if recv.is_empty() {
				self.envs[mi].fns.add(name.clone(), sig)
			} else {
				self.envs[mi].methods.add(f"{recv}.{name}", sig)
			}
		}
		ConstDef(name, _, _, _) => {
			self.envs[mi].consts.add(name.clone(), self.tys.t_unknown)
		}
		_ => void
	}
}

fn var Checker.resolve_decl_sig(mi UInt, d &Decl) Void {
	match d.kind {
		TypeDef(name, tps, fields, _, _, _) => {
			self.tparams = Set[String]()
			for tp in tps { void self.tparams.add(tp.name.clone()) }

			var finfos = List[FieldInfo](reserve: fields.length())

			for f in fields {
				fty := self.resolve_type_ref(f.ty)
				finfos.append(FieldInfo(
					name: f.name.clone(), ty: fty, has_default: f.default_val != null
				))
			}

			self.tparams = Set[String]()

			old := self.envs[mi].types.get(name)

			if old != null {
				var upd = old.clone()
				upd.fields = finfos
				self.envs[mi].types.add(name.clone(), upd)
			}
		}
		EnumDef(name, tps, cases, _, _) => {
			self.tparams = Set[String]()
			for tp in tps { void self.tparams.add(tp.name.clone()) }

			var cinfos = List[CaseInfo](reserve: cases.length())

			for ci in 0..cases.length() {
				c := cases[ci]
				var cf = List[FieldInfo](reserve: c.fields.length())
				for f in c.fields {
					cf.append(FieldInfo(
						name: f.name.clone(), ty: self.resolve_type_ref(f.ty),
						has_default: f.default_val != null
					))
				}
				cinfos.append(
					CaseInfo(
						name: c.name.clone(), tag: ci.to_uint32() or 0, fields: cf
					)
				)
			}

			self.tparams = Set[String]()

			old := self.envs[mi].enums.get(name)

			if old != null {
				var upd = old.clone()
				upd.cases = cinfos
				self.envs[mi].enums.add(name.clone(), upd)
			}
		}
		Fn(name, recv, recv_tps, rvar, _, _, tps, params, ret, _, is_exp, is_ext) => {
			self.tparams = Set[String]()
			for tp in recv_tps { void self.tparams.add(tp.clone()) }
			for tp in tps { void self.tparams.add(tp.name.clone()) }

			var pnames = List[String](reserve: params.length())
			var ptys = List[UInt32](reserve: params.length())

			for p in params {
				pnames.append(p.name.clone())

				var pty = self.tys.t_unknown
				pt_ref := p.ty
				if pt_ref != null { pty = self.resolve_type_ref(pt_ref) }
				ptys.append(pty)
			}

			var rty = self.tys.t_void
			if ret != null { rty = self.resolve_type_ref(ret) }
			self.tparams = Set[String]()

			sig := FnSig(
				mod_idx: mi.to_uint32() or 0, name: name.clone(),
				receiver: recv.clone(), recv_var: rvar, param_names: pnames,
				param_tys: ptys, ret_ty: rty, is_extern: is_ext, is_export: is_exp
			)

			if recv.is_empty() {
				self.envs[mi].fns.add(name.clone(), sig)
			} else {
				self.envs[mi].methods.add(f"{recv}.{name}", sig)
			}
		}
		ConstDef(name, ty, val, _) => {
			var cty = self.tys.t_unknown

			if ty != null {
				cty = self.resolve_type_ref(ty)
			} else {
				cty = self.check_expr(val, self.tys.t_unknown)
			}
			self.envs[mi].consts.add(name.clone(), cty)
		}
		_ => void
	}
}

fn var Checker.check_decl_body(d &Decl) Void {
	match d.kind {
		Fn(name, recv, recv_tps, rvar, _, _, tps, params, _, body, _, is_ext) => {
			if is_ext or body.is_empty() { return }

			self.tparams = Set[String]()
			for tp in recv_tps { void self.tparams.add(tp.clone()) }
			for tp in tps { void self.tparams.add(tp.name.clone()) }

			sig := if recv.is_empty() {
				self.lookup_fn(name)
			} else {
				self.lookup_method(recv, name)
			}
			self.cur_ret = self.tys.t_void
			if sig != null { self.cur_ret = sig.ret_ty }
			self.cur_self = if not recv.is_empty() {
				self.tys.add(TyData.Named(self.cur_mod, recv.clone(), []))
			} else {
				self.tys.t_unknown
			}
			self.push_scope()
			if not recv.is_empty() {
				self.define(LocalVar(
					name: "self", ty: self.cur_self, is_var: rvar, is_borrowed: true,
					span: d.span.clone()
				))
			}

			for i in 0..params.length() {
				p := params[i]
				var pty = self.tys.t_unknown
				if sig != null and i < sig.param_tys.length() {
					pty = sig.param_tys[i]
				}
				self.define(LocalVar(
					name: p.name.clone(), ty: pty, is_var: p.is_var,
					is_borrowed: self.is_borrow_ty(pty), span: p.span.clone()
				))
			}

			self.check_stmts(body)
			self.pop_scope()
			self.tparams = Set[String]()
		}
		TestDef(_, body) | BenchDef(_, body) => {
			self.cur_ret = self.tys.add(TyData.Result(self.tys.t_void))
			self.cur_self = self.tys.t_unknown
			self.push_scope()
			self.check_stmts(body)
			self.pop_scope()
		}
		_ => void
	}
}

fn Checker.is_borrow_ty(id UInt32) Bool {
	return match self.tys.get(id) {
		Borrow(_, _) => true
		_ => false
	}
}

fn var Checker.unwrap_result_or_nullable(id UInt32) UInt32 {
	return match self.tys.get(self.tys.resolve(id)) {
		Result(x) | Nullable(x) => x
		_ => self.tys.t_unknown
	}
}

fn var Checker.unwrap_nullable_or_self(id UInt32) UInt32 {
	return match self.tys.get(self.tys.resolve(id)) {
		Nullable(x) => x
		_ => id
	}
}

fn var Checker.iter_prim_elem_ty(k PrimKind, ity UInt32) UInt32 {
	return match k {
		Int | UInt | Int64 | UInt64 => ity
		Bytes => self.tys.t_u8
		String => self.tys.t_string
		_ => self.tys.t_int
	}
}

fn var Checker.iter_elem_ty(ity UInt32) UInt32 {
	return match self.tys.get(self.tys.unwrap_borrow(ity)).clone() {
		ListTy(e) | SetTy(e) | ArrayTy(e, _) => e
		MapTy(k, _) => k
		Prim(k) => self.iter_prim_elem_ty(k, ity)
		_ => self.tys.t_int
	}
}

fn var Checker.iter_val_ty(ity UInt32) UInt32 {
	return match self.tys.get(self.tys.unwrap_borrow(ity)) {
		MapTy(_, v) => v
		_ => self.tys.t_unknown
	}
}

fn is_null_lit(e &Expr) Bool {
	return match e.kind {
		NullLit => true
		_ => false
	}
}

fn null_ne_var(left, right &Expr) String {
	if not is_null_lit(right) { return "" }

	return match left.kind {
		Name(n) => n.clone()
		_ => ""
	}
}

fn var Checker.check_unary_op(op UnaryOp, oty UInt32) UInt32 {
	return match op {
		Not => self.tys.t_bool
		Neg | BitNot => oty
		Try => self.unwrap_result_or_nullable(oty)
	}
}

fn var Checker.check_or_ty(lty UInt32) UInt32 {
	return match self.tys.get(self.tys.resolve(lty)) {
		Nullable(inner) => inner
		_ => self.tys.t_bool
	}
}

fn var Checker.check_bin_op(op BinOp, lty, rty UInt32) UInt32 {
	return match op {
		Eq | Ne | Lt | Le | Gt | Ge | And => self.tys.t_bool
		Or => self.check_or_ty(lty)
		Range | RangeInc => lty
		_ => {
			void self.tys.unify(lty, rty)
			lty
		}
	}
}

fn var Checker.expected_list_elem(expected UInt32) UInt32 {
	exp_id := self.tys.unwrap_borrow(expected)
	exp_d := self.tys.get(exp_id).clone()

	return match exp_d {
		ListTy(x) => x
		_ => self.tys.fresh_var()
	}
}

fn var Checker.index_result_ty(oty UInt32) UInt32 {
	return match self.tys.get(self.tys.unwrap_borrow(oty)).clone() {
		ListTy(el) | ArrayTy(el, _) => el
		MapTy(_, v) => self.tys.add(TyData.Nullable(v))
		Prim(k) => if k == PrimKind.Bytes { self.tys.t_u8 } else { self.tys.t_unknown }
		_ => self.tys.t_unknown
	}
}

fn var Checker.check_stmts(stmts &List[Stmt]) Void {
	for s in stmts { self.check_stmt(s) }
}

fn var Checker.check_stmt(s &Stmt) Void {
	match s.kind {
		Bind(name, ty_ref, value, is_var) => {
			var exp = self.tys.t_unknown
			if ty_ref != null { exp = self.resolve_type_ref(ty_ref) }

			vty := self.check_expr(value, exp)
			final_ty := if ty_ref != null { exp } else { vty }
			if ty_ref != null and not self.tys.unify(exp, vty) {
				self.diags.type_err(
					s.span.clone(),
					f"cannot bind {self.tys.name_of(vty)} to {self.tys.name_of(exp)}"
				)
			}
			if name != "_" {
				self.define(LocalVar(
					name: name.clone(), ty: final_ty, is_var: is_var,
					is_borrowed: false, span: s.span.clone()
				))
			}
		}
		Destructure(names, value, is_var) => {
			void self.check_expr(value, self.tys.t_unknown)
			for nm in names {
				if nm != "_" {
					self.define(LocalVar(
						name: nm.clone(), ty: self.tys.t_unknown, is_var: is_var,
						is_borrowed: false, span: s.span.clone()
					))
				}
			}
		}
		Assign(target, _, value) => {
			tty := self.check_expr(target, self.tys.t_unknown)
			vty := self.check_expr(value, tty)
			void self.tys.unify(tty, vty)
		}
		ExprStmt(expr, _) => {
			void self.check_expr(expr, self.tys.t_unknown)
		}
		Return(val) => {
			if val != null {
				vty := self.check_expr(val, self.cur_ret)
				void self.tys.unify(self.cur_ret, vty)
			}
		}
		IfStmt(cond, bind_name, then_b, else_b) => {
			cty := self.check_expr(cond, self.tys.t_unknown)
			self.push_scope()

			if not bind_name.is_empty() and bind_name != "_" {
				inner := self.unwrap_result_or_nullable(cty)
				self.define(LocalVar(
					name: bind_name.clone(), ty: inner, is_var: false,
					is_borrowed: false, span: s.span.clone()
				))
			} else {
				self.apply_null_narrowing(cond, true)
			}

			self.check_stmts(then_b)
			self.pop_scope()

			if not else_b.is_empty() {
				self.push_scope()
				self.check_stmts(else_b)
				self.pop_scope()
			}
		}
		WhileStmt(cond, body) => {
			void self.check_expr(cond, self.tys.t_bool)
			self.push_scope()
			self.check_stmts(body)
			self.pop_scope()
		}
		ForStmt(v1, v2, iter, body) => {
			ity := self.check_expr(iter, self.tys.t_unknown)
			self.push_scope()
			if v1 != "_" {
				self.define(LocalVar(
					name: v1.clone(), ty: self.iter_elem_ty(ity), is_var: false,
					is_borrowed: false, span: s.span.clone()
				))
			}
			if not v2.is_empty() and v2 != "_" {
				self.define(LocalVar(
					name: v2.clone(), ty: self.iter_val_ty(ity), is_var: false,
					is_borrowed: false, span: s.span.clone()
				))
			}
			self.check_stmts(body)
			self.pop_scope()
		}
		BreakStmt | ContinueStmt => void
	}
}

fn var Checker.apply_null_narrowing(cond &Expr, truth Bool) Void {
	match cond.kind {
		Binary(op, left, right) => {
			if op == BinOp.Ne and truth {
				nm := null_ne_var(left, right)

				if not nm.is_empty() {
					lv := self.lookup_local(nm)

					if lv != null {
						inner := self.unwrap_nullable_or_self(lv.ty)
						self.define(LocalVar(
							name: nm, ty: inner, is_var: lv.is_var,
							is_borrowed: lv.is_borrowed, span: lv.span
						))
					}
				}
			}
		}
		_ => void
	}
}

fn var Checker.check_expr(e &Expr, expected UInt32) UInt32 {
	ty := match e.kind {
		IntLit(_) => if self.tys.is_int(expected) { expected } else { self.tys.t_int }
		FloatLit(_) => if self.tys.is_float(
			expected
		) { expected } else { self.tys.t_float }
		ByteLit(_) => self.tys.t_u8
		BoolLit(_) => self.tys.t_bool
		StrLit(_) => self.tys.t_string
		VoidLit => self.tys.t_void
		NullLit => if expected != self.tys.t_unknown {
			expected
		} else {
			self.tys.add(TyData.Nullable(self.tys.fresh_var()))
		}
		SelfRef => self.cur_self
		FStr(_, exprs) => {
			for sub in exprs { void self.check_expr(sub, self.tys.t_unknown) }
			self.tys.t_string
		}
		Name(nm) => self.check_name(nm, e.span)
		Unary(op, operand) => self.check_unary_op(
			op, self.check_expr(operand, self.tys.t_unknown)
		)
		Binary(op, left, right) => {
			lty := self.check_expr(left, self.tys.t_unknown)
			rty := self.check_expr(right, lty)
			self.check_bin_op(op, lty, rty)
		}
		ListLit(items) => {
			elem := self.expected_list_elem(expected)

			for it in items {
				ity := self.check_expr(it, elem)
				void self.tys.unify(elem, ity)
			}
			self.tys.add(TyData.ListTy(self.tys.resolve(elem)))
		}
		MapLit(entries) => {
			var kt = self.tys.fresh_var()
			var vt = self.tys.fresh_var()

			for ent in entries {
				void self.tys.unify(kt, self.check_expr(ent.key, kt))
				void self.tys.unify(vt, self.check_expr(ent.val, vt))
			}
			self.tys.add(TyData.MapTy(self.tys.resolve(kt), self.tys.resolve(vt)))
		}
		Member(obj, field) => self.check_member(obj, field)
		Index(obj, idx) => {
			oty := self.check_expr(obj, self.tys.t_unknown)
			void self.check_expr(idx, self.tys.t_unknown)
			self.index_result_ty(oty)
		}
		Call(callee, targs, args) => self.check_call(callee, targs, args, expected)
		IfExpr(cond, bind_name, then_b, else_b) => {
			void self.check_expr(cond, self.tys.t_unknown)
			self.push_scope()
			if not bind_name.is_empty() and bind_name != "_" {
				self.define(LocalVar(
					name: bind_name.clone(), ty: self.tys.t_unknown, is_var: false,
					is_borrowed: false, span: e.span.clone()
				))
			}

			t_ty := self.check_block_value(then_b, expected)
			self.pop_scope()
			self.push_scope()

			e_ty := self.check_block_value(else_b, t_ty)
			self.pop_scope()
			void self.tys.unify(t_ty, e_ty)
			t_ty
		}
		MatchExpr(scrut, arms) => self.check_match(scrut, arms, expected, e.span)
		Lambda(params, ret, body) => {
			self.push_scope()

			var ptys = List[UInt32](reserve: params.length())

			for p in params {
				var pt = self.tys.fresh_var()
				pt_ref := p.ty
				if pt_ref != null { pt = self.resolve_type_ref(pt_ref) }
				ptys.append(pt)
				if p.name != "_" {
					self.define(LocalVar(
						name: p.name.clone(), ty: pt, is_var: p.is_var,
						is_borrowed: false, span: p.span.clone()
					))
				}
			}

			old_ret := self.cur_ret
			var rty = self.tys.fresh_var()
			if ret != null { rty = self.resolve_type_ref(ret) }
			self.cur_ret = rty
			self.check_stmts(body)
			self.cur_ret = old_ret
			self.pop_scope()
			self.tys.add(TyData.FnTy(ptys, self.tys.resolve(rty)))
		}
		OrElse(left, right) => {
			lty := self.check_expr(left, self.tys.t_unknown)
			inner := self.unwrap_nullable_or_self(lty)
			void self.check_expr(right, inner)
			inner
		}
	}

	return self.set_expr_ty(e.id, ty)
}

fn var Checker.check_block_value(stmts &List[Stmt], expected UInt32) UInt32 {
	if stmts.is_empty() { return self.tys.t_void }

	for i in 0..(stmts.length() - 1) { self.check_stmt(stmts[i]) }

	last := stmts[stmts.length() - 1]

	return match last.kind {
		ExprStmt(e, _) => self.check_expr(e, expected)
		_ => {
			self.check_stmt(last)
			self.tys.t_void
		}
	}
}

fn var Checker.check_name(nm &String, sp &Span) UInt32 {
	lv := self.lookup_local(nm)
	if lv != null { return lv.ty }

	cty := self.envs[self.cur_mod.to_uint64()].consts.get(nm)
	if cty != null { return cty }

	fsig := self.lookup_fn(nm)
	if fsig != null { return fsig.ret_ty }
	if self.lookup_type_info(nm) != null or self.lookup_enum(nm) != null {
		return self.tys.t_unknown
	}

	return self.tys.t_unknown
}

fn var Checker.check_member(obj &Expr, field &String) UInt32 {
	oty := self.check_expr(obj, self.tys.t_unknown)
	unwrapped := self.tys.unwrap_borrow(oty)

	return match self.tys.get(unwrapped).clone() {
		Named(_, tname, _) => {
			ti := self.lookup_type_info(tname)
			if ti != null {
				for f in ti.fields {
					if f.name == field { return f.ty }
				}
			}
			self.tys.t_unknown
		}
		_ => self.tys.t_unknown
	}
}

fn var Checker.check_call(
	callee &Expr, targs &List[TypeRef], args &List[Arg], expected UInt32
) UInt32 {
	var rtargs = List[UInt32](reserve: targs.length())
	for ta in targs { rtargs.append(self.resolve_type_ref(ta)) }

	match callee.kind {
		Name(nm) => {
			if nm == "print" {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return self.tys.t_void
			}

			if nm == "ok" {
				vty := if args.is_empty() {
					self.tys.t_void
				} else {
					self.check_expr(args[0].value, self.tys.t_unknown)
				}
				return self.tys.add(TyData.Result(vty))
			}

			if nm == "error" {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return if expected != self.tys.t_unknown {
					expected
				} else {
					self.tys.add(TyData.Result(self.tys.fresh_var()))
				}
			}

			if nm == "Error" {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return self.tys.t_error
			}

			if nm == "panic" {
				for a in args {
					void self.check_expr(a.value, self.tys.t_string)
				}
				return self.tys.t_never
			}

			if nm == "List" and rtargs.length() == 1 {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return self.tys.add(TyData.ListTy(rtargs[0]))
			}

			if nm == "Map" and rtargs.length() == 2 {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return self.tys.add(TyData.MapTy(rtargs[0], rtargs[1]))
			}

			if nm == "Set" and rtargs.length() == 1 {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return self.tys.add(TyData.SetTy(rtargs[0]))
			}

			// Type constructor
			ti := self.lookup_type_info(nm)

			if ti != null {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return self.tys.add(TyData.Named(ti.mod_idx, nm.clone(), rtargs))
			}

			// Function call
			fsig := self.lookup_fn(nm)

			if fsig != null {
				for i in 0..args.length() {
					exp := if i < fsig.param_tys.length() { fsig.param_tys[i] } else { self.tys.t_unknown }
					void self.check_expr(args[i].value, exp)
				}

				return fsig.ret_ty
			}

			// Local callable
			lv := self.lookup_local(nm)
			for a in args { void self.check_expr(a.value, self.tys.t_unknown) }
			if lv != null { return self.fn_ret_ty(lv.ty) }

			return self.tys.t_unknown
		}
		Member(obj, mname) => {
			ecty := self.check_enum_ctor_call(obj, rtargs, args)
			if ecty != null { return ecty }

			oty := self.check_expr(obj, self.tys.t_unknown)
			for a in args { void self.check_expr(a.value, self.tys.t_unknown) }
			return self.builtin_or_user_method_ret(oty, mname)
		}
		_ => {
			void self.check_expr(callee, self.tys.t_unknown)
			for a in args { void self.check_expr(a.value, self.tys.t_unknown) }
			return self.tys.t_unknown
		}
	}
}

fn var Checker.fn_ret_ty(ty UInt32) UInt32 {
	return match self.tys.get(self.tys.resolve(ty)) {
		FnTy(_, r) => r
		_ => self.tys.t_unknown
	}
}

fn var Checker.check_enum_ctor_call(
	obj &Expr, rtargs List[UInt32], args &List[Arg]
) UInt32? {
	return match obj.kind {
		Name(en) => {
			ei := self.lookup_enum(en)

			if ei != null {
				for a in args {
					void self.check_expr(a.value, self.tys.t_unknown)
				}
				return self.tys.add(TyData.Named(ei.mod_idx, en.clone(), rtargs))
			}
			null
		}
		_ => null
	}
}

fn var Checker.list_method_ret(u, el UInt32, mname &String) UInt32 {
	return match mname {
		"length" => self.tys.t_uint
		"is_empty" | "contains" => self.tys.t_bool
		"append" | "extend" | "set" | "clear" | "sort" | "reverse" => self.tys.t_void
		"pop" | "first" | "last" => self.tys.add(TyData.Nullable(el))
		"clone" => u
		"join" => self.tys.t_string
		_ => self.tys.t_unknown
	}
}

fn var Checker.map_method_ret(k, v UInt32, mname &String) UInt32 {
	return match mname {
		"length" => self.tys.t_uint
		"is_empty" | "contains" | "remove" => self.tys.t_bool
		"set" | "clear" | "edit" => self.tys.t_void
		"get" | "take" => self.tys.add(TyData.Nullable(v))
		"keys" => self.tys.add(TyData.ListTy(k))
		"values" => self.tys.add(TyData.ListTy(v))
		_ => self.tys.t_unknown
	}
}

fn var Checker.string_method_ret(mname &String) UInt32 {
	return match mname {
		"length" => self.tys.t_uint
		"is_empty" | "contains" | "starts_with" | "ends_with" => self.tys.t_bool
		"clone" | "trim" | "slice" | "replace" | "to_lower" | "to_upper" => self.tys.t_string
		"split" | "lines" => self.tys.add(TyData.ListTy(self.tys.t_string))
		"to_bytes" | "view_bytes" => self.tys.t_bytes
		"parse_int" => self.tys.add(TyData.Nullable(self.tys.t_int))
		"index_of" | "last_index_of" => self.tys.add(TyData.Nullable(self.tys.t_uint))
		_ => self.tys.t_unknown
	}
}

fn var Checker.int_method_ret(mname &String) UInt32 {
	return match mname {
		"to_string" => self.tys.t_string
		"to_int" | "to_int_wrapping" => self.tys.t_int
		"to_uint64" | "to_uint64_wrapping" => self.tys.t_uint
		"to_uint32" => self.tys.add(TyData.Nullable(self.tys.t_u32))
		_ => self.tys.t_unknown
	}
}

fn var Checker.prim_method_ret(pk PrimKind, mname &String) UInt32 {
	return match pk {
		String => self.string_method_ret(mname)
		Int | UInt | Int32 | UInt32 | Int8 | UInt8 | Int64 | UInt64 => self.int_method_ret(
			mname
		)
		_ => self.tys.t_unknown
	}
}

fn var Checker.result_method_ret(inner UInt32, mname &String) UInt32 {
	return match mname {
		"is_ok" | "is_error" => self.tys.t_bool
		"get" | "get_or" => inner
		_ => self.tys.t_unknown
	}
}

fn var Checker.builtin_or_user_method_ret(oty UInt32, mname &String) UInt32 {
	u := self.tys.unwrap_borrow(oty)

	return match self.tys.get(u).clone() {
		Named(_, tname, _) => {
			m := self.lookup_method(tname, mname)
			if m != null { return m.ret_ty }
			self.tys.t_unknown
		}
		ListTy(el) => self.list_method_ret(u, el, mname)
		MapTy(k, v) => self.map_method_ret(k, v, mname)
		Prim(pk) => self.prim_method_ret(pk, mname)
		Result(inner) => self.result_method_ret(inner, mname)
		_ => self.tys.t_unknown
	}
}

fn var Checker.check_match(
	scrut &Expr, arms &List[MatchArm], expected UInt32, sp &Span
) UInt32 {
	sty := self.check_expr(scrut, self.tys.t_unknown)
	is_int := self.tys.is_int(sty)
	var seen_cases = Set[String]()
	var has_wild = false
	var res_ty = expected

	for arm in arms {
		if arm.pats.length() > 1 {
			for p in arm.pats {
				if p.is_wild {
					self.diags.type_err(
						p.span.clone(), "wildcard '_' cannot be combined with '|'"
					)
				}
			}
		}

		var first_names = List[String]()

		for pi in 0..arm.pats.length() {
			pat := arm.pats[pi]
			if pat.is_wild { has_wild = true }

			pexpr := pat.expr
			pend := pat.range_end

			if pend != null {
				if not is_int {
					self.diags.type_err(
						pat.span.clone(),
						f"range pattern requires an integer match value, found {self.tys.name_of(sty)}",
					)
				}
				if pexpr != null { void self.check_expr(pexpr, sty) }
				void self.check_expr(pend, sty)
			} else if pexpr != null {
				match pexpr.kind {
					Name(cn) => {
						if seen_cases.contains(cn) {
							self.diags.type_err(
								pat.span.clone(), f"duplicate match case '{cn}'"
							)
						}
						void seen_cases.add(cn.clone())
					}
					_ => { void self.check_expr(pexpr, sty) }
				}
			}

			// Check binding-name consistency across | alternatives
			var cur_names = pat.bindings.filter(b => b != "_")
			cur_names.sort()

			if pi == 0 {
				first_names = cur_names
			} else if cur_names != first_names {
				self.diags.type_err(
					pat.span.clone(),
					"alternative patterns combined with '|' must bind the same names"
				)
			}
		}

		self.push_scope()
		for bname in first_names {
			self.define(LocalVar(
				name: bname.clone(), ty: self.tys.t_unknown, is_var: false,
				is_borrowed: false, span: arm.span.clone()
			))
		}
		self.check_stmts(arm.body)

		av_expr := arm.value

		if av_expr != null {
			aty := self.check_expr(av_expr, res_ty)
			if res_ty == self.tys.t_unknown { res_ty = aty }
		}

		self.pop_scope()
	}

	// Exhaustiveness check for enum scrutinees
	match self.tys.get(self.tys.unwrap_borrow(sty)).clone() {
		Named(_, ename, _) => {
			ei := self.lookup_enum(ename)

			if ei != null and not has_wild {
				missing := ei.cases.filter(c => not seen_cases.contains(c.name)).map(
					c => c.name.clone()
				)
				if not missing.is_empty() {
					self.diags.type_err(
						sp.clone(),
						f"non-exhaustive match on {ename}; missing: {missing.join(", ")}",
					)
				}
			}
		}
		_ => void
	}

	return res_ty
}
