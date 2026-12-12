// Redundant call-argument label removal (`ms fmt --drop-labels`).
// Exact port of src/compiler/check/drop_labels.c and src/cli/fmt_labels.c.
import (
	offset_to_pos from "./diag_fmt.ms",
	FmtEdit, fmt_apply_edits, fmt_slice from "./fmt_text.ms",
	HK_CALL, HK_ENUM_INIT, HK_IFACE_CALL, HK_STRUCT_INIT, HirModule from "@hir/hir.ms",
	TY_ERROR, enum_idx, is_enum_ty, is_struct_ty, struct_idx from "@hir/types.ms",
	AST_NONE,
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BLOCK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_FOR,
	NK_FSTR_LIT,
	NK_IDENT,
	NK_IF,
	NK_INDEX,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_RANGE,
	NK_RETURN,
	NK_TEST_DECL,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_TYPE_DECL,
	NK_UNARY,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
	fstr_body, fstr_expression, fstr_interpolations from "@syntax/fstring.ms",
	parse from "@syntax/parser.ms",
	Diagnostic from "@syntax/span.ms",
)

MAX_PARAMS Int := 64

type LabelWalker {
	// The module tree, then the trees of the f-text interpolations met so far; `tree`
	// is the one being walked.
	trees List[Ast]
	tree Int
	src String
	src_len Int
	hir_calls Map[String, UInt32]
	scopes List[List[String]]
	edits List[FmtEdit]
}

fn span_key(start, end UInt32) String => f"{start}:{end}"

fn build_hir_call_index(hir &HirModule) Map[String, UInt32] {
	var index = Map[String, UInt32]()
	var file0 = Map[String, Bool]()
	n := hir.tags.length()
	var i = 1

	while i < n.to_int_wrapping() {
		nid := i.to_uint32() or 0
		tag := hir.tag(nid)

		if (
			tag == HK_CALL or tag == HK_IFACE_CALL or tag == HK_STRUCT_INIT
			or tag == HK_ENUM_INIT
		) {
			sp := hir.span(nid)
			key := span_key(sp.start, sp.end)

			if sp.file == 0 or file0.get(key) == null {
				index[key.clone()] = nid
				if sp.file == 0 {
					file0[key] = true
				}
			}
		}

		i += 1
	}

	return index
}

fn LabelWalker.is_shadowed(name &String) Bool {
	var si = self.scopes.length()

	while si > 0 {
		si -= 1

		scope := self.scopes[si]
		var bi = 0

		while bi < scope.length().to_int_wrapping() {
			if scope[bi] == name {
				return true
			}

			bi += 1
		}
	}

	return false
}

fn var LabelWalker.push_scope() Void {
	self.scopes.append(List[String]())
}

fn var LabelWalker.pop_scope() Void {
	if not self.scopes.is_empty() {
		void self.scopes.pop()
	}
}

fn var LabelWalker.define(name &String) Void {
	if name.is_empty() or name == "_" or self.scopes.is_empty() {
		return
	}

	self.scopes[self.scopes.length() - 1].append(name.clone())
}

fn LabelWalker.resolve_callee_params(hir &HirModule, call_id UInt32) List[String]? {
	tag := self.trees[self.tree].tag(call_id)
	var has_recv = false
	var bare_name = ""
	var has_type_apply = false

	if tag == NK_CALL {
		bare_name = self.trees[self.tree].strings.get(
			self.trees[self.tree].lhs(call_id)
		).clone()
	} else if tag == NK_CALL_EXPR {
		var callee = self.trees[self.tree].lhs(call_id)

		while self.trees[self.tree].tag(callee) == NK_TYPE_APPLY {
			has_type_apply = true
			callee = self.trees[self.tree].lhs(callee)
		}

		ctag := self.trees[self.tree].tag(callee)

		if ctag == NK_IDENT {
			bare_name = self.trees[self.tree].strings.get(
				self.trees[self.tree].lhs(callee)
			).clone()
		} else if ctag == NK_MEMBER {
			has_recv = true
		} else {
			return null
		}
	} else {
		return null
	}

	// Never drop labels on calls to shadowed local bindings / closures.
	if not bare_name.is_empty() and self.is_shadowed(bare_name) {
		return null
	}

	sp := self.trees[self.tree].span(call_id)
	nid := self.hir_calls.get(span_key(sp.start, sp.end))

	if nid == null {
		if has_type_apply and has_recv {
			var member = self.trees[self.tree].lhs(call_id)
			while self.trees[self.tree].tag(member) == NK_TYPE_APPLY {
				member = self.trees[self.tree].lhs(member)
			}
			return self.resolve_generic_method_params(hir, call_id, member)
		}

		return null
	}

	htag := hir.tag(nid)

	// Never drop labels on enum case constructors (MS_REF_CASE).
	if htag == HK_ENUM_INIT {
		return null
	}

	if htag == HK_STRUCT_INIT {
		sid := hir.lhs(nid).to_int()
		if sid < 0 or sid >= hir.structs.length().to_int_wrapping() {
			return null
		}

		st := hir.structs[sid]
		var params = List[String]()
		var fi = 0

		while fi < st.field_names.length().to_int_wrapping() {
			params.append(st.field_names[fi].clone())
			fi += 1
		}

		return params
	}

	var fn_id = -1

	if htag == HK_CALL {
		if hir.ty(nid) == TY_ERROR {
			return null
		}

		fn_id = hir.lhs(nid).to_int()
	} else if htag == HK_IFACE_CALL {
		ex := hir.rhs(nid).to_int()
		if ex + 1 >= hir.extra.length().to_int_wrapping() {
			return null
		}

		fn_id = hir.extra[ex + 1].to_int()
	} else {
		return null
	}

	if fn_id < 0 or fn_id >= hir.funcs.length().to_int_wrapping() {
		return null
	}

	fn_def := hir.funcs[fn_id]
	var params = List[String]()
	var start_p = 0

	// Skip implicit `self` receiver parameter on method calls.
	if (
		has_recv and not fn_def.param_names.is_empty()
		and fn_def.param_names[0] == "self"
	) {
		start_p = 1
	}

	var pi = start_p

	while pi < fn_def.param_names.length().to_int_wrapping() {
		params.append(fn_def.param_names[pi].clone())
		pi += 1
	}

	return params
}

fn LabelWalker.resolve_generic_method_params(
	hir &HirModule, call_id, member_id UInt32
) List[String]? {
	call_sp := self.trees[self.tree].span(call_id)
	recv_ast := self.trees[self.tree].lhs(member_id)
	mname := self.trees[self.tree].strings.get(self.trees[self.tree].rhs(member_id))
	var rty = TY_ERROR

	if self.trees[self.tree].tag(recv_ast) == NK_IDENT {
		rname := self.trees[self.tree].strings.get(self.trees[self.tree].lhs(recv_ast))
		var best_fn = -1
		var best_len = 0
		var fi = 0

		while fi < hir.funcs.length().to_int_wrapping() {
			fsp := hir.funcs[fi].span

			if (fsp.file == 0 and fsp.start <= call_sp.start and call_sp.end <= fsp.end) {
				flen := (fsp.end - fsp.start).to_int()

				if best_fn < 0 or flen < best_len {
					best_fn = fi
					best_len = flen
				}
			}

			fi += 1
		}

		if best_fn >= 0 {
			enc := hir.funcs[best_fn]
			var li = enc.local_names.length()

			while li > 0 {
				li -= 1

				if enc.local_names[li] == rname and li < enc.local_types.length() {
					rty = enc.local_types[li]
					break
				}
			}
		}
	} else {
		rsp := self.trees[self.tree].span(recv_ast)
		rnid := self.hir_calls.get(span_key(rsp.start, rsp.end))
		if rnid != null {
			rty = hir.ty(rnid)
		}
	}

	var type_name = ""

	if is_struct_ty(rty) {
		sid := struct_idx(rty)
		if sid >= 0 and sid < hir.structs.length().to_int_wrapping() {
			type_name = hir.structs[sid].name.clone()
		}
	} else if is_enum_ty(rty) {
		eid := enum_idx(rty)
		if eid >= 0 and eid < hir.enums.length().to_int_wrapping() {
			type_name = hir.enums[eid].name.clone()
		}
	}

	if type_name.is_empty() {
		return null
	}

	mono := (type_name.index_of("__M") or 18446744073709551615).to_int_wrapping()
	base_name := if mono >= 0 {
		fmt_slice(type_name, 0, mono)
	} else {
		type_name.clone()
	}
	exact := f"{type_name}__{mname}"
	base_key := f"{base_name}__{mname}"
	var fi = 0

	while fi < hir.funcs.length().to_int_wrapping() {
		fn_def := hir.funcs[fi]

		if fn_def.name == exact or fn_def.name == base_key {
			var params = List[String]()
			var pi = if (
				not fn_def.param_names.is_empty() and fn_def.param_names[0] == "self"
			) {
				1
			} else {
				0
			}

			while pi < fn_def.param_names.length().to_int_wrapping() {
				params.append(fn_def.param_names[pi].clone())
				pi += 1
			}

			return params
		}

		fi += 1
	}

	return null
}

fn drop_label_cuts(src &String, from, to, name_len Int, var edits &List[FmtEdit]) Void {
	gap := fmt_slice(src, from, to)

	if not gap.contains("//") and not gap.contains("/*") {
		edits.append(FmtEdit(from, to, ""))
		return
	}

	gbs := gap.view_bytes()
	glen := gbs.length()
	var colon = name_len

	while colon < glen.to_int_wrapping() {
		if gbs[colon] == 58 {
			break
		}

		if (
			gbs[colon] == 47 and colon + 1 < glen.to_int_wrapping()
			and gbs[colon + 1] == 47
		) {
			colon += 2
			while colon < glen.to_int_wrapping() and gbs[colon] != 10 {
				colon += 1
			}
			continue
		}

		if (
			gbs[colon] == 47 and colon + 1 < glen.to_int_wrapping()
			and gbs[colon + 1] == 42
		) {
			colon += 2
			while (
				colon + 1 < glen.to_int_wrapping()
				and not (gbs[colon] == 42 and gbs[colon + 1] == 47)
			) {
				colon += 1
			}
			if colon + 1 < glen.to_int_wrapping() {
				colon += 2
			}
			continue
		}

		colon += 1
	}

	if colon >= glen.to_int_wrapping() {
		return
	}

	var spaces = colon + 1
	while spaces < glen.to_int_wrapping() and (gbs[spaces] == 32 or gbs[spaces] == 9) {
		spaces += 1
	}
	edits.append(FmtEdit(from, from + name_len, ""))
	edits.append(FmtEdit(from + colon, from + spaces, ""))
}

fn var LabelWalker.check_call(hir &HirModule, call_id UInt32) Void {
	params := self.resolve_callee_params(hir, call_id)
	if params == null or params.length().to_int_wrapping() > MAX_PARAMS {
		return
	}

	pcount := params.length()
	var supplied = List[Bool]()
	var s = 0

	while s < pcount.to_int_wrapping() {
		supplied.append(false)
		s += 1
	}

	ex := self.trees[self.tree].rhs(call_id).to_int()
	argc := self.trees[self.tree].extra[ex].to_int()
	var a = 0

	while a < argc {
		arg := self.trees[self.tree].extra[ex + 1 + a]
		var first = 0
		while first < pcount.to_int_wrapping() and supplied[first] {
			first += 1
		}

		if self.trees[self.tree].tag(arg) == NK_NAMED_ARG {
			lbl := self.trees[self.tree].strings.get(self.trees[self.tree].lhs(arg))
			val := self.trees[self.tree].rhs(arg)
			p := params.index_of(lbl)

			if p != null {
				if (
					first == p.to_int_wrapping() and val != AST_NONE
					and self.trees[self.tree].tag(val) == NK_IDENT
				) {
					vname := self.trees[self.tree].strings.get(
						self.trees[self.tree].lhs(val)
					)
					from := self.trees[self.tree].span(arg).start.to_int()
					to := self.trees[self.tree].span(val).start.to_int()
					if vname == lbl and from < to and to <= self.src_len {
						drop_label_cuts(
							self.src, from, to, lbl.length().to_int_wrapping(),
							self.edits
						)
					}
				}

				supplied[p] = true
			}
		} else if first < pcount.to_int_wrapping() {
			supplied[first.to_uint64_wrapping()] = true
		}

		a += 1
	}
}

fn var LabelWalker.walk_block(hir &HirModule, id UInt32) Void {
	if id == AST_NONE {
		return
	}

	if self.trees[self.tree].tag(id) != NK_BLOCK {
		self.walk_stmt(hir, id)
		return
	}

	self.push_scope()

	ex := self.trees[self.tree].lhs(id).to_int()
	cnt := self.trees[self.tree].rhs(id).to_int()
	var i = 0

	while i < cnt {
		self.walk_stmt(hir, self.trees[self.tree].extra[ex + i])
		i += 1
	}

	self.pop_scope()
}

fn var LabelWalker.walk_stmt(hir &HirModule, id UInt32) Void {
	if id == AST_NONE {
		return
	}

	tag := self.trees[self.tree].tag(id)

	if tag == NK_BLOCK {
		self.walk_block(hir, id)
	} else if tag == NK_LET or tag == NK_VAR {
		self.walk_expr(hir, self.trees[self.tree].rhs(id))

		name_id := self.trees[self.tree].lhs(id)
		if name_id != 0 {
			self.define(self.trees[self.tree].strings.get(name_id).clone())
		}
	} else if tag == NK_TYPED_BIND {
		ex := self.trees[self.tree].rhs(id).to_int()
		self.walk_expr(hir, self.trees[self.tree].extra[ex + 2])

		name_id := self.trees[self.tree].lhs(id)
		if name_id != 0 {
			self.define(self.trees[self.tree].strings.get(name_id).clone())
		}
	} else if tag == NK_ASSIGN {
		self.walk_expr(hir, self.trees[self.tree].rhs(id))
	} else if tag == NK_ASSIGN_TARGET {
		self.walk_expr(hir, self.trees[self.tree].lhs(id))
		self.walk_expr(hir, self.trees[self.tree].rhs(id))
	} else if tag == NK_RETURN or tag == NK_EXPR_STMT or tag == NK_VOID_STMT {
		self.walk_expr(hir, self.trees[self.tree].lhs(id))
	} else if tag == NK_WHILE {
		self.walk_expr(hir, self.trees[self.tree].lhs(id))
		self.walk_block(hir, self.trees[self.tree].rhs(id))
	} else if tag == NK_FOR {
		ex := self.trees[self.tree].rhs(id).to_int()
		self.walk_expr(hir, self.trees[self.tree].extra[ex])
		self.push_scope()

		vname := self.trees[self.tree].lhs(id)
		if vname != 0 {
			self.define(self.trees[self.tree].strings.get(vname).clone())
		}
		self.walk_block(hir, self.trees[self.tree].extra[ex + 1])
		self.pop_scope()
	} else if tag == NK_FN_DECL {
		self.walk_fn(hir, id)
	} else {
		self.walk_expr(hir, id)
	}
}

fn var LabelWalker.walk_expr(hir &HirModule, id UInt32) Void {
	if id == AST_NONE {
		return
	}

	tag := self.trees[self.tree].tag(id)

	if tag == NK_CALL or tag == NK_CALL_EXPR {
		self.check_call(hir, id)
		if tag == NK_CALL_EXPR {
			self.walk_expr(hir, self.trees[self.tree].lhs(id))
		}

		ex := self.trees[self.tree].rhs(id).to_int()
		argc := self.trees[self.tree].extra[ex].to_int()
		var i = 0

		while i < argc {
			self.walk_expr(hir, self.trees[self.tree].extra[ex + 1 + i])
			i += 1
		}
	} else if tag == NK_NAMED_ARG or tag == NK_UNARY {
		self.walk_expr(hir, self.trees[self.tree].rhs(id))
	} else if tag == NK_BINARY {
		ex := self.trees[self.tree].rhs(id).to_int()
		self.walk_expr(hir, self.trees[self.tree].extra[ex])
		self.walk_expr(hir, self.trees[self.tree].extra[ex + 1])
	} else if tag == NK_IF {
		self.walk_expr(hir, self.trees[self.tree].lhs(id))

		ex := self.trees[self.tree].rhs(id).to_int()
		self.walk_block(hir, self.trees[self.tree].extra[ex])
		self.walk_block(hir, self.trees[self.tree].extra[ex + 1])
	} else if tag == NK_MEMBER or tag == NK_TRY or tag == NK_TYPE_APPLY {
		self.walk_expr(hir, self.trees[self.tree].lhs(id))
	} else if tag == NK_INDEX or tag == NK_RANGE {
		self.walk_expr(hir, self.trees[self.tree].lhs(id))
		self.walk_expr(hir, self.trees[self.tree].rhs(id))
	} else if tag == NK_LIST_LIT {
		ex := self.trees[self.tree].lhs(id).to_int()
		cnt := self.trees[self.tree].rhs(id).to_int()
		var i = 0

		while i < cnt {
			self.walk_expr(hir, self.trees[self.tree].extra[ex + i])
			i += 1
		}
	} else if tag == NK_MAP_LIT {
		ex := self.trees[self.tree].lhs(id).to_int()
		pairs := self.trees[self.tree].rhs(id).to_int()
		var i = 0

		while i < pairs * 2 {
			self.walk_expr(hir, self.trees[self.tree].extra[ex + i])
			i += 1
		}
	} else if tag == NK_MATCH {
		self.walk_expr(hir, self.trees[self.tree].lhs(id))

		ex := self.trees[self.tree].rhs(id).to_int()
		arms := self.trees[self.tree].extra[ex].to_int()
		var i = 0

		while i < arms {
			self.push_scope()
			self.walk_stmt(hir, self.trees[self.tree].extra[ex + 1 + i * 2 + 1])
			self.pop_scope()
			i += 1
		}
	} else if tag == NK_LAMBDA {
		ex := self.trees[self.tree].lhs(id).to_int()
		pc := self.trees[self.tree].extra[ex].to_int()
		self.push_scope()

		var i = 0

		while i < pc {
			self.define(
				self.trees[self.tree].strings.get(
					self.trees[self.tree].extra[ex + 1 + i]
				).clone()
			)
			i += 1
		}

		self.walk_stmt(hir, self.trees[self.tree].rhs(id))
		self.pop_scope()
	} else if tag == NK_BLOCK {
		self.walk_block(hir, id)
	} else if tag == NK_FSTR_LIT {
		self.walk_interpolations(hir, id)
	}
}

// The calls inside the `{expression}`s of an f-text literal, read from the literal's
// text as the checker reads it.
fn var LabelWalker.walk_interpolations(hir &HirModule, id UInt32) Void {
	at := self.trees[self.tree].span(id).clone()
	body := fstr_body(self.src.slice(
		at.start.to_int().to_uint64_wrapping(), at.end.to_int().to_uint64_wrapping()
	))
	outer := self.tree

	for found in fstr_interpolations(body) {
		self.trees.append(fstr_expression(body, found, at.file, at.start))
		self.tree = (self.trees.length() - 1).to_int_wrapping()
		if not self.trees[self.tree].decls.is_empty() {
			self.walk_expr(hir, self.trees[self.tree].decls[0])
		}
	}

	self.tree = outer
}

fn var LabelWalker.walk_fn(hir &HirModule, decl UInt32) Void {
	ex := self.trees[self.tree].rhs(decl).to_int()
	pc := self.trees[self.tree].extra[ex + 2].to_int()
	body := self.trees[self.tree].extra[ex + 3 + pc * 2]
	if body == AST_NONE {
		return
	}

	self.push_scope()

	var i = 0

	while i < pc {
		self.define(
			self.trees[self.tree].strings.get(
				self.trees[self.tree].extra[ex + 3 + i * 2]
			).clone()
		)
		i += 1
	}

	self.walk_block(hir, body)
	self.pop_scope()
}

export fn drop_redundant_labels(hir &HirModule, src &String) String {
	ast := parse(0, src)
	if not ast.diags.is_empty() {
		return src.clone()
	}

	var walker = LabelWalker(
		trees: [ast], tree: 0, src: src.clone(),
		src_len: src.length().to_int_wrapping(), hir_calls: build_hir_call_index(hir),
		scopes: List[List[String]](), edits: List[FmtEdit]()
	)
	var di = 0

	while di < walker.trees[walker.tree].decls.length().to_int_wrapping() {
		decl := walker.trees[walker.tree].decls[di]
		tag := walker.trees[walker.tree].tag(decl)

		if tag == NK_FN_DECL {
			walker.walk_fn(hir, decl)
		} else if tag == NK_CONST_DECL {
			ex := walker.trees[walker.tree].rhs(decl).to_int()
			walker.walk_expr(hir, walker.trees[walker.tree].extra[ex + 2])
		} else if tag == NK_TEST_DECL {
			walker.walk_block(hir, walker.trees[walker.tree].rhs(decl))
		} else if tag == NK_TYPE_DECL {
			ex := walker.trees[walker.tree].rhs(decl).to_int()
			fc := walker.trees[walker.tree].extra[ex + 1].to_int()
			var fi = 0

			while fi < fc {
				walker.walk_expr(
					hir, walker.trees[walker.tree].extra[ex + 2 + fi * 3 + 2]
				)
				fi += 1
			}
		}

		di += 1
	}

	if walker.edits.is_empty() {
		return src.clone()
	}

	return fmt_apply_edits(src, walker.edits)
}

// Formats the error message when `--drop-labels` is invoked on source that fails type
// checking.
export fn format_drop_labels_error(
	display, src &String, diags &List[Diagnostic]
) String {
	if diags.is_empty() {
		return f"{display}: --drop-labels needs source that checks"
	}

	first := diags[0]
	pos := offset_to_pos(src, first.span.start)
	count := diags.length()
	return f"{display}:{pos.line}:{pos.column}: {first.phase}: {first.message}\n--drop-labels needs source that checks ({count} error(s)); fix them, then re-run ms fmt --drop-labels {display}"
}
