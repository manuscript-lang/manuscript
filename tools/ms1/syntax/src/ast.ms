// Packed Structure-of-Arrays AST (~13 bytes/node + side extra pool + cold spans).
// Node 0 is AST_NONE. Variable-length lists live contiguously in `extra`.
import Diagnostic, Span, StringTable, span_none, string_table_new from "./span.ms"

export AST_NONE UInt32 := 0
// Declarations
export NK_FN_DECL UInt8 := 1  // a=name_id, b=extra_idx -> [ret_type_name, flags, param_count, (pname, ptype)..., body_node]
export NK_IMPORT_DECL UInt8 := 2  // a=extra_idx -> [group_count, (path_str, name_count, (orig, alias)...)...]
export NK_TYPE_DECL UInt8 := 3  // a=name_id, b=extra_idx -> [flags, field_count, (fname, ftype_node, default_expr)...]
export NK_ENUM_DECL UInt8 := 4  // a=name_id, b=extra_idx -> [flags, case_count, (cname, field_count, ...)...]
export NK_INTERFACE_DECL UInt8 := 5  // a=name_id, b=extra_idx -> [flags, method_count, method_nodes...]
export NK_TYPE_ALIAS UInt8 := 6  // a=name_id, b=type_node
export NK_CONST_DECL UInt8 := 7  // a=name_id, b=extra_idx -> [flags, type_node, init_expr]
export NK_TEST_DECL UInt8 := 8  // a=name_str_id, b=body_block
export NK_EXTERN_TYPE UInt8 := 9  // a=name_id, b=flags
// Statements
export NK_BLOCK UInt8 := 10  // a=extra_idx, b=stmt_count
export NK_RETURN UInt8 := 11  // a=expr (or 0 for bare return), b=0
export NK_LET UInt8 := 12  // a=name_id, b=init_expr (immutable `:=`)
export NK_VAR UInt8 := 13  // a=name_id, b=init_expr (mutable `var`)
export NK_ASSIGN UInt8 := 14  // a=name_id (or target expr), b=rhs_expr
export NK_WHILE UInt8 := 15  // a=cond_expr, b=body_block
export NK_EXPR_STMT UInt8 := 16  // a=expr, b=0
export NK_FOR UInt8 := 17  // a=var_name_id, b=extra_idx -> [iter_expr, body_block]
export NK_BREAK UInt8 := 18  // a=0, b=0
export NK_CONTINUE UInt8 := 19  // a=0, b=0
export NK_VOID_STMT UInt8 := 20  // a=expr, b=0
export NK_ASSIGN_TARGET UInt8 := 21  // a=target_expr, b=rhs_expr (field/index assign)
export NK_TYPED_BIND UInt8 := 22  // a=name_id, b=extra_idx -> [is_var, ty_node, init_expr]
// Expressions
export NK_INT_LIT UInt8 := 30  // a=ints_idx, b=0
export NK_BOOL_LIT UInt8 := 31  // a=0|1, b=0
export NK_STR_LIT UInt8 := 32  // a=str_id, b=0
export NK_IDENT UInt8 := 33  // a=name_id, b=0
export NK_UNARY UInt8 := 34  // a=op (UOP_*), b=operand
export NK_BINARY UInt8 := 35  // a=op (BOP_*), b=extra_idx -> [lhs, rhs]
export NK_CALL UInt8 := 36  // a=callee_name_id, b=extra_idx -> [arg_count, arg0, ...]
export NK_IF UInt8 := 37  // a=cond_expr, b=extra_idx -> [then_node, else_node (or 0)]
export NK_FLOAT_LIT UInt8 := 38  // a=str_id, b=0
export NK_NULL_LIT UInt8 := 39  // a=0, b=0
export NK_VOID_LIT UInt8 := 40  // a=0, b=0
export NK_FSTR_LIT UInt8 := 41  // a=str_id, b=0
export NK_MEMBER UInt8 := 42  // a=target_expr, b=field_name_id
export NK_INDEX UInt8 := 43  // a=target_expr, b=index_expr
export NK_TRY UInt8 := 44  // a=operand, b=0 (postfix `?`)
export NK_LIST_LIT UInt8 := 45  // a=extra_idx, b=elem_count
export NK_MAP_LIT UInt8 := 46  // a=extra_idx -> [(k, v)...], b=pair_count
export NK_LAMBDA UInt8 := 47  // a=extra_idx -> [param_count, params..., has_types, types..., ret, flags..., starts..., defaults...], b=body_expr_or_block
export NK_MATCH UInt8 := 48  // a=scrutinee, b=extra_idx -> [arm_count, (pat_node, body_node)...]
export NK_CALL_EXPR UInt8 := 49  // a=callee_expr, b=extra_idx -> [arg_count, arg0, ...]
export NK_TYPE_APPLY UInt8 := 50  // a=target_expr, b=extra_idx -> [targ_count, targs...]
export NK_RANGE UInt8 := 51  // a=start_expr, b=end_expr
export NK_NAMED_ARG UInt8 := 52  // a=label_str_id, b=expr_node
// Type expressions
export NK_TYPE_REF UInt8 := 60  // a=name_id, b=extra_idx -> [flags, arg_count, args...]
export NK_TYPE_FN UInt8 := 61  // a=extra_idx -> [param_count, params...], b=ret_type
export NK_TYPE_ARRAY UInt8 := 62  // a=len (UInt32), b=elem_type_node
// Unary ops
export UOP_NEG UInt32 := 1
export UOP_NOT UInt32 := 2
export UOP_POS UInt32 := 3
export UOP_BITNOT UInt32 := 4
// Binary ops
export BOP_ADD UInt32 := 1
export BOP_SUB UInt32 := 2
export BOP_MUL UInt32 := 3
export BOP_DIV UInt32 := 4
export BOP_MOD UInt32 := 5
export BOP_EQ UInt32 := 6
export BOP_NE UInt32 := 7
export BOP_LT UInt32 := 8
export BOP_LE UInt32 := 9
export BOP_GT UInt32 := 10
export BOP_GE UInt32 := 11
export BOP_AND UInt32 := 12
export BOP_OR UInt32 := 13
export BOP_RANGE UInt32 := 15
export BOP_BITAND UInt32 := 16
export BOP_BITOR UInt32 := 17
export BOP_BITXOR UInt32 := 18
export BOP_SHL UInt32 := 19
export BOP_SHR UInt32 := 20
export BOP_USHR UInt32 := 21

export type Ast {
	tags List[UInt8]
	a List[UInt32]
	b List[UInt32]
	extra List[UInt32]
	spans List[Span]
	ints List[Int]
	strings StringTable
	decls List[UInt32]
	diags List[Diagnostic]
	name_spans Map[UInt32, Span] = Map[UInt32, Span]()
	// `name :=` of an immutable binding, the text a fix rewrites to `var name =`.
	let_head_spans Map[UInt32, Span] = Map[UInt32, Span]()
	// The `bench` blocks among the declarations, and for each the `ints` index of its
	// `per` count (operations per iteration).
	bench_decls List[UInt32] = []
	bench_per List[UInt32] = []
	tparam_decls List[UInt32] = []
	tparam_starts List[UInt32] = []
	tparam_counts List[UInt32] = []
	tparam_names List[UInt32] = []
	tparam_bound_counts List[UInt32] = []
	tparam_bounds List[UInt32] = []
	tparam_defaults List[UInt32] = []
	opaque_decls List[UInt32] = []
	exported_aliases List[UInt32] = []
	extern_decls List[UInt32] = []
	packed_decls List[UInt32] = []
	union_decls List[UInt32] = []
	extern_link_names Map[UInt32, String] = Map[UInt32, String]()
	// `extern fn f(a CInt, ...)`: the declarations written with a final `...`.
	variadic_decls List[UInt32] = []
	union_types List[UInt32] = []
	iface_method_decls List[UInt32] = []
	iface_method_modes List[UInt32] = []
	iface_method_starts List[UInt32] = []
	receiver_decls List[UInt32] = []
	receiver_param_counts List[UInt32] = []
	// The type nodes written between a method's receiver brackets, kept for a method
	// whose receiver names a pattern (`fn Box[fn(Int) T].apply`) rather than names.
	receiver_arg_decls List[UInt32] = []
	receiver_arg_nodes List[List[UInt32]] = []
}

// Declared type parameters of one declaration: the name ids, then per name the
// bound type nodes (`counts` of them, flat in `bounds`) and the default type node
// (0 when absent).
export type TypeParamList {
	names List[UInt32] = []
	counts List[UInt32] = []
	bounds List[UInt32] = []
	defaults List[UInt32] = []
}

export type TypeParamInfo {
	name String
	bounds List[UInt32]
	default UInt32
}

export fn ast_new() Ast {
	var ast = Ast([], [], [], [], [], [], string_table_new(), [], [])

	// Reserve index 0 as AST_NONE.
	ast.tags.append(0)
	ast.a.append(0)
	ast.b.append(0)
	ast.spans.append(span_none())
	return ast
}

fn var Ast.add_type_params(decl UInt32, params &TypeParamList) Void {
	if params.names.is_empty() { return }

	start := self.tparam_names.length().to_uint32() or 0
	self.tparam_decls.append(decl)
	self.tparam_starts.append(start)
	self.tparam_counts.append(params.names.length().to_uint32() or 0)
	self.tparam_names.extend(params.names)
	self.tparam_bound_counts.extend(params.counts)
	self.tparam_bounds.extend(params.bounds)
	self.tparam_defaults.extend(params.defaults)
}

// Passing mode of parameter `i` of function `decl`: 1 for `move`, 2 for `hold`, 0
// otherwise (`var` is recorded separately).
fn Ast.fn_param_mode(decl UInt32, i Int) UInt32 {
	ex := self.b[decl.to_int()].to_int()
	pcount := self.extra[ex + 2].to_int()
	idx := ex + 6 + pcount * 5 + i
	return if idx < self.extra.length().to_int_wrapping() { self.extra[idx] } else { 0 }
}

// Source offset of the name of parameter `i` of function `decl`.
fn Ast.fn_param_start(decl UInt32, i Int) UInt32 {
	ex := self.b[decl.to_int()].to_int()
	pcount := self.extra[ex + 2].to_int()
	idx := ex + 6 + pcount * 6 + i
	return if idx < self.extra.length().to_int_wrapping() { self.extra[idx] } else { 0 }
}

// Passing mode of parameter `i` of function type `node`: 1 `move`, 2 `hold`, 4 `var`.
fn Ast.fn_type_param_mode(node UInt32, i Int) UInt32 {
	ex := self.a[node.to_int()].to_int()
	count := self.extra[ex].to_int()
	idx := ex + 1 + count + i
	return if idx < self.extra.length().to_int_wrapping() { self.extra[idx] } else { 0 }
}

// Source offset of field `i` of type declaration `decl`.
fn Ast.type_field_start(decl UInt32, i Int) UInt32 {
	ex := self.b[decl.to_int()].to_int()
	count := self.extra[ex + 1].to_int()
	return self.extra[ex + 2 + count * 3 + i]
}

// Source offset of case `c` of enum declaration `decl`, or of field `f` of that case
// when `f` is not negative.
fn Ast.enum_member_start(decl UInt32, c, f Int) UInt32 {
	ex := self.b[decl.to_int()].to_int()
	cases := self.extra[ex + 1].to_int()
	var counts = List[Int]()
	var cursor = ex + 2

	for _i in 0..cases {
		cnt := self.extra[cursor + 1].to_int()
		counts.append(cnt)
		cursor += 2 + cnt * 2
	}

	for i in 0..cases {
		if i == c {
			return if f < 0 { self.extra[cursor] } else { self.extra[cursor + 1 + f] }
		}

		cursor += 1 + counts[i]
	}

	return 0
}

// Whether the type alias `decl` was written `export type`.
fn Ast.is_exported_alias(decl UInt32) Bool {
	for d in self.exported_aliases {
		if d == decl { return true }
	}
	return false
}

// How an interface method is written before its `fn`: 4 for `var`, 8 for `move`
// (the receiver bits of a function's flags), 0 otherwise.
fn Ast.interface_method_mode(decl UInt32) UInt32 {
	for i in 0..self.iface_method_decls.length().to_int_wrapping() {
		if self.iface_method_decls[i] == decl { return self.iface_method_modes[i] }
	}
	return 0
}

// Where an interface method starts, including a mode word before its `fn`.
fn Ast.interface_method_start(decl UInt32) UInt32 {
	for i in 0..self.iface_method_decls.length().to_int_wrapping() {
		if self.iface_method_decls[i] == decl { return self.iface_method_starts[i] }
	}
	return self.spans[decl.to_int()].start
}

// Whether type node `node` is a union `A | B` (its extra holds the two sides).
fn Ast.is_union_type(node UInt32) Bool {
	for n in self.union_types {
		if n == node { return true }
	}
	return false
}

// Whether `decl` was written `extern type`.
fn Ast.is_extern_decl(decl UInt32) Bool {
	for d in self.extern_decls {
		if d == decl { return true }
	}
	return false
}

// Whether `decl` was written `extern packed type`.
fn Ast.is_packed_decl(decl UInt32) Bool {
	for d in self.packed_decls {
		if d == decl { return true }
	}
	return false
}

// Whether `decl` was written `extern union`.
fn Ast.is_union_decl(decl UInt32) Bool {
	for d in self.union_decls {
		if d == decl { return true }
	}
	return false
}

// Whether `decl` is a C variadic `extern fn`.
fn Ast.is_variadic_decl(decl UInt32) Bool {
	return self.variadic_decls.contains(decl)
}

// Optional link symbol from `extern fn ... from "sym"`, or `""` when absent.
fn Ast.extern_link_name(decl UInt32) String {
	s := self.extern_link_names.get(decl)
	if s != null { return s.clone() }

	return ""
}

// Whether a function declaration's flags mark a `{ ... }` bodiless stub.
export fn is_bodiless_flag(flags UInt32) Bool => ((flags / 32) % 2) == 1

// Whether `decl` was written `opaque type` or `opaque enum`.
fn Ast.is_opaque(decl UInt32) Bool {
	for d in self.opaque_decls {
		if d == decl { return true }
	}
	return false
}

// How many of a method's type parameters are the receiver's own
// (`fn Map[K, V].get[D]` has 2); 0 for a plain function.
fn Ast.receiver_type_param_count(decl UInt32) Int {
	for i in 0..self.receiver_decls.length().to_int_wrapping() {
		if self.receiver_decls[i] == decl {
			return self.receiver_param_counts[i].to_int()
		}
	}
	return 0
}

// The receiver's type nodes of a method written with a pattern; empty otherwise.
fn Ast.receiver_args(decl UInt32) List[UInt32] {
	for i in 0..self.receiver_arg_decls.length().to_int_wrapping() {
		if self.receiver_arg_decls[i] == decl {
			return self.receiver_arg_nodes[i].clone()
		}
	}
	return []
}

// Type parameters of `decl` with their bound and default type nodes.
fn Ast.type_param_info(decl UInt32) List[TypeParamInfo] => self.type_param_info_after(
	decl, 0
)

// Those after the first `skip` (a method's own, past its receiver's).
fn Ast.type_param_info_after(decl UInt32, skip Int) List[TypeParamInfo] {
	var out = List[TypeParamInfo]()

	for i in 0..self.tparam_decls.length().to_int_wrapping() {
		if self.tparam_decls[i] != decl { continue }

		start := self.tparam_starts[i].to_int()
		cnt := self.tparam_counts[i].to_int()
		var cursor = 0
		for k in 0..start {
			cursor += self.tparam_bound_counts[k].to_int()
		}

		for j in 0..cnt {
			var bounds = List[UInt32]()

			for _b in 0..self.tparam_bound_counts[start + j].to_int() {
				bounds.append(self.tparam_bounds[cursor])
				cursor += 1
			}

			if j < skip { continue }

			out.append(TypeParamInfo(
				self.strings.get(self.tparam_names[start + j]).clone(), bounds,
				self.tparam_defaults[start + j]
			))
		}

		return out
	}

	return out
}

fn Ast.type_params(decl UInt32) List[String] {
	var out = List[String]()

	for i in 0..self.tparam_decls.length().to_int_wrapping() {
		if self.tparam_decls[i] != decl { continue }

		start := self.tparam_starts[i].to_int()
		cnt := self.tparam_counts[i].to_int()
		for j in 0..cnt {
			out.append(self.strings.get(self.tparam_names[start + j]).clone())
		}
		return out
	}

	return out
}

fn var Ast.add_node(tag UInt8, a, b UInt32, span Span) UInt32 {
	id := self.tags.length().to_uint32() or 0
	self.tags.append(tag)
	self.a.append(a)
	self.b.append(b)
	self.spans.append(span)
	return id
}

fn var Ast.add_int(value Int) UInt32 {
	id := self.ints.length().to_uint32() or 0
	self.ints.append(value)
	return id
}

fn var Ast.push_extra(val UInt32) UInt32 {
	idx := self.extra.length().to_uint32() or 0
	self.extra.append(val)
	return idx
}

fn Ast.tag(id UInt32) UInt8 => self.tags[id.to_int()]

fn Ast.lhs(id UInt32) UInt32 => self.a[id.to_int()]

fn Ast.rhs(id UInt32) UInt32 => self.b[id.to_int()]

fn hold Ast.span(id UInt32) &Span => self.spans[id.to_int()]

// The span of a binding's or function's name (`v` in `var v = e`), else the node's own
// span.
fn Ast.name_span(id UInt32) Span {
	found := self.name_spans.get(id)
	if found != null { return found.clone() }

	return self.spans[id.to_int()].clone()
}

export type ImportBinding {
	path, orig, alias String
}

fn Ast.imports() List[ImportBinding] {
	var out = List[ImportBinding]()

	for decl in self.decls {
		if self.tag(decl) != NK_IMPORT_DECL { continue }

		ex := self.lhs(decl).to_int()
		if ex >= self.extra.length().to_int_wrapping() { continue }

		groups := self.extra[ex].to_int()
		var cursor = ex + 1

		for _g in 0..groups {
			if cursor + 1 >= self.extra.length().to_int_wrapping() { break }

			path_id := self.extra[cursor]
			name_count := self.extra[cursor + 1].to_int()
			path := if path_id != 0 {
				self.strings.get(path_id).clone()
			} else {
				""
			}
			cursor += 2

			for _k in 0..name_count {
				if cursor + 1 >= self.extra.length().to_int_wrapping() { break }

				orig := self.strings.get(self.extra[cursor]).clone()
				alias := self.strings.get(self.extra[cursor + 1]).clone()
				out.append(ImportBinding(path: path.clone(), orig: orig, alias: alias))
				cursor += 2
			}
		}
	}

	return out
}

fn Ast.import_paths() List[String] {
	var paths = List[String]()

	for decl in self.decls {
		if self.tag(decl) != NK_IMPORT_DECL { continue }

		ex := self.lhs(decl).to_int()
		if ex >= self.extra.length().to_int_wrapping() { continue }

		groups := self.extra[ex].to_int()
		var cursor = ex + 1

		for _g in 0..groups {
			if cursor + 1 >= self.extra.length().to_int_wrapping() { break }

			path_id := self.extra[cursor]
			name_count := self.extra[cursor + 1].to_int()
			cursor += 2 + name_count * 2
			if path_id != 0 {
				paths.append(self.strings.get(path_id).clone())
			}
		}
	}

	return paths
}

// Whether a function literal gives any parameter a default.
fn Ast.lambda_has_default(node UInt32) Bool {
	ex := self.lhs(node).to_int()
	pc := self.extra[ex].to_int()
	if self.extra[ex + 2] != 1 { return false }

	at := ex + 4 * pc + 3
	if at + pc > self.extra.length().to_int_wrapping() { return false }

	for k in 0..pc {
		if self.extra[at + k] != AST_NONE { return true }
	}
	return false
}

// Removes the opening line break, closing-line indentation, and up to that many
// leading spaces or tabs from each line of a triple-quoted text literal body
// (matching C `src/compiler/syntax/parse_text.c`).
export fn dedent_multiline(body &String) String {
	bytes := body.view_bytes()
	n := bytes.length()
	var last = 0
	var i = n

	while i > 0 {
		if bytes.get(i - 1).to_int() == 10 {
			last = (i - 1).to_int_wrapping()
			break
		}

		i -= 1
	}

	indent := n.to_int_wrapping() - last - 1
	first := if last < 1 { last } else { 1 }
	var parts = List[String]()
	var cur = first
	var seg_start = first
	var line_begin = true

	while cur < last {
		if line_begin {
			if cur > seg_start {
				parts.append(
					body.slice(
						seg_start.to_uint64_wrapping(), cur.to_uint64_wrapping()
					)
				)
			}

			var blanks = 0

			while (
				blanks < indent
				and cur < last
				and (
					bytes.get(cur.to_uint64_wrapping()).to_int() == 32
					or bytes.get(cur.to_uint64_wrapping()).to_int() == 9
				)
			) {
				blanks += 1
				cur += 1
			}

			seg_start = cur
			line_begin = false
			continue
		}

		c := bytes.get(cur.to_uint64_wrapping()).to_int()
		cur += 1
		if c == 10 {
			line_begin = true
		}
	}

	if cur > seg_start {
		parts.append(
			body.slice(
				seg_start.to_uint64_wrapping(), cur.to_uint64_wrapping()
			)
		)
	}
	return parts.join("")
}
