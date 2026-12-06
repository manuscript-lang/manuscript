// The function that derives one operation (equality, text) for one named type.
//
// A record or enum can reach itself through a list, an optional or a field, so an
// operation written out at every use would never end. The operation is made once per
// type, as a function the checker adds to the module, and each use is a call to it. The
// function is entered in the table before its body is written, so a type that reaches
// itself calls the function it is part of.
import (
	Checker from "./check_state.ms",
	HIR_NONE, HK_BLOCK, HK_CALL, HK_RETURN, HirFunc, PURITY_TOTAL from "./hir.ms",
	TY_ERROR, TY_VOID from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// The checker's view of the function being checked: a derived function has its own
// locals, and the function that asked for it gets its own back.
type CheckerFn {
	locals Map[String, UInt32]
	local_names List[String]
	local_sites List[String]
	local_depths List[Int]
	local_types List[UInt32]
	local_mut List[Bool]
	local_temp List[Bool]
	local_is_ptr List[Bool]
	narrowed Map[String, UInt32]
	scope_locals List[List[UInt32]]
	moved_locals Map[UInt32, Bool]
	current_ret UInt32
	current_purity UInt8
	loop_depth Int
	inferring_ret, in_lambda Bool
}

// Writes the body of a derived function: `params` are its parameter locals, in order.
export type DeriveBody = fn(var Checker, UInt32, List[UInt32], Span) UInt32

fn leave_fn(var cx Checker) CheckerFn {
	saved := CheckerFn(
		locals: cx.locals.clone(),
		local_names: cx.local_names.clone(),
		local_sites: cx.local_sites.clone(),
		local_depths: cx.local_depths.clone(),
		local_types: cx.local_types.clone(),
		local_mut: cx.local_mut.clone(),
		local_temp: cx.local_temp.clone(),
		local_is_ptr: cx.local_is_ptr.clone(),
		narrowed: cx.narrowed.clone(),
		scope_locals: cx.scope_locals.clone(),
		moved_locals: cx.moved_locals.clone(),
		current_ret: cx.current_ret,
		current_purity: cx.current_purity,
		loop_depth: cx.loop_depth,
		inferring_ret: cx.inferring_ret,
		in_lambda: cx.in_lambda,
	)
	cx.locals = Map[String, UInt32]()
	cx.local_names = []
	cx.local_sites = []
	cx.local_depths = []
	cx.local_types = []
	cx.local_mut = []
	cx.local_temp = []
	cx.local_is_ptr = []
	cx.narrowed = Map[String, UInt32]()
	cx.scope_locals = []
	cx.moved_locals = Map[UInt32, Bool]()
	cx.current_ret = TY_ERROR
	cx.current_purity = PURITY_TOTAL
	cx.loop_depth = 0
	cx.inferring_ret = false
	cx.in_lambda = false
	return saved
}

fn return_to_fn(var cx Checker, move saved CheckerFn) Void {
	cx.locals = saved.locals
	cx.local_names = saved.local_names
	cx.local_sites = saved.local_sites
	cx.local_depths = saved.local_depths
	cx.local_types = saved.local_types
	cx.local_mut = saved.local_mut
	cx.local_temp = saved.local_temp
	cx.local_is_ptr = saved.local_is_ptr
	cx.narrowed = saved.narrowed
	cx.scope_locals = saved.scope_locals
	cx.moved_locals = saved.moved_locals
	cx.current_ret = saved.current_ret
	cx.current_purity = saved.current_purity
	cx.loop_depth = saved.loop_depth
	cx.inferring_ret = saved.inferring_ret
	cx.in_lambda = saved.in_lambda
}

// A call of the function `kind` derives for `ty`, with `args` as its parameters (each a
// node the call owns); `ret` is its result type, `param_names` name its parameters.
// `body` writes the function the first time `ty` asks for `kind`.
export fn derived_call(
	var cx Checker,
	kind String,
	ty,
	ret UInt32,
	param_names List[String],
	body DeriveBody,
	args List[UInt32],
	move span Span,
) UInt32 {
	name := f"__derive_{kind}_{ty}"
	known := cx.method_fns.get(name)
	var fid UInt32 = 0

	if known != null {
		fid = known
	} else {
		fid = derive_fn(cx, name, ty, ret, param_names, body, span.clone())
	}

	cex := cx.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { _p := cx.hir.push_extra(a) }
	cx.bump_purity(cx.hir.funcs[fid.to_int()].purity)
	return cx.hir.add_node(HK_CALL, ret, fid, cex, span)
}

export fn derive_fn(
	var cx Checker,
	name String,
	ty,
	ret UInt32,
	param_names List[String],
	body DeriveBody,
	move span Span,
) UInt32 {
	fid := cx.hir.funcs.length().to_uint32() or 0
	ptypes := param_names.map(_n => ty)
	pvars := param_names.map(_n => false)
	pdefs := param_names.map(_n => HIR_NONE)
	cx.method_fns[name.clone()] = fid
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())

	// The entry stands in the module while the body is written, so a type that reaches
	// itself finds it; the body replaces it below.
	cx.hir.funcs.append(
		HirFunc(
			id: fid,
			name: name.clone(),
			exported: false,
			is_extern: false,
			purity: PURITY_TOTAL,
			param_names: param_names.clone(),
			param_types: ptypes.clone(),
			ret_type: ret,
			local_names: [],
			local_types: [],
			local_mut: [],
			body: HIR_NONE,
			span: span.clone(),
			param_is_var: pvars.clone(),
			param_defaults: pdefs.clone(),
			synthetic: true,
		)
	)

	saved := leave_fn(cx)
	params := param_names.map(n => cx.declare_local(n, ty, false))
	result := body(cx, ty, params, span.clone())
	ret_h := cx.hir.add_node(HK_RETURN, TY_VOID, result, 0, span.clone())
	bex := cx.hir.push_extra(ret_h)
	blk := cx.hir.add_node(HK_BLOCK, TY_VOID, bex, 1, span.clone())
	made := HirFunc(
		id: fid,
		name: name.clone(),
		exported: false,
		is_extern: false,
		purity: cx.current_purity,
		param_names: param_names.clone(),
		param_types: ptypes,
		ret_type: ret,
		local_names: cx.local_names.clone(),
		local_types: cx.local_types.clone(),
		local_mut: cx.local_mut.clone(),
		local_temp: cx.local_temp.clone(),
		body: blk,
		span: span,
		param_is_var: pvars,
		param_defaults: pdefs,
		local_is_ptr: cx.local_is_ptr.clone(),
		synthetic: true,
	)
	return_to_fn(cx, saved)
	cx.hir.funcs[fid.to_int()] = made
	return fid
}
