// Deterministic canonical text printer for MIR (`--emit mir`).
import (
	MIR_NONE,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BIT_AND,
	MOP_BIT_CLZ,
	MOP_BIT_CTZ,
	MOP_BIT_OR,
	MOP_BIT_POPCNT,
	MOP_BIT_ROTL,
	MOP_BIT_ROTR,
	MOP_BIT_SHL,
	MOP_BIT_SSHR,
	MOP_BIT_USHR,
	MOP_BIT_XOR,
	MOP_BLOCK_PARAM,
	MOP_BRIF,
	MOP_CALL,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_CMP_GT,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_CMP_NE,
	MOP_DIV_CHK,
	MOP_DROP,
	MOP_FABS,
	MOP_FCEIL,
	MOP_FFLOOR,
	MOP_FIELD_GET,
	MOP_FSQRT,
	MOP_FTRUNC,
	MOP_ICONST,
	MOP_JMP,
	MOP_LIST_CONST_VIEW,
	MOP_LIST_NEW_CAP,
	MOP_LIST_SORT_CMP,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_UPDATE,
	MOP_MOD_CHK,
	MOP_MUL,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_OR,
	MOP_RET,
	MOP_STACK_LOW,
	MOP_STR_APPEND,
	MOP_STR_JOIN_GROW,
	MOP_STR_LINE_AT,
	MOP_STR_SPLIT_AT,
	MOP_STR_SPLIT_FRAME,
	MOP_STR_VIEW,
	MOP_SUB,
	MOP_SUB_CHK,
	MOP_TASK_GROW,
	MOP_UNWINDING,
	MOP_WRAP_ADD,
	MOP_WRAP_MUL,
	MOP_WRAP_SUB,
	MirFunc,
	MirModule,
	edge_args_of from "./mir.ms",
	type_display from "@hir/types.ms",
)

fn op_name(op UInt8) String {
	if op == MOP_LIST_CONST_VIEW { return "list.const.view" }
	if op == MOP_LIST_NEW_CAP { return "list.new.cap" }
	if op == MOP_STR_APPEND { return "str.append" }
	if op == MOP_STR_JOIN_GROW { return "str.join.grow" }
	if op == MOP_STR_VIEW { return "str.view" }
	if op == MOP_STR_LINE_AT { return "str.line.at" }
	if op == MOP_STR_SPLIT_AT { return "str.split.at" }
	if op == MOP_STR_SPLIT_FRAME { return "str.split.frame" }
	if op == MOP_BIT_AND { return "and" }
	if op == MOP_BIT_OR { return "or" }
	if op == MOP_BIT_XOR { return "xor" }
	if op == MOP_BIT_SHL { return "shl" }
	if op == MOP_BIT_SSHR { return "sshr" }
	if op == MOP_BIT_USHR { return "ushr" }
	if op == MOP_BIT_ROTL { return "rotl" }
	if op == MOP_BIT_ROTR { return "rotr" }
	if op == MOP_WRAP_ADD { return "iadd" }
	if op == MOP_WRAP_SUB { return "isub" }
	if op == MOP_WRAP_MUL { return "imul" }
	if op == MOP_BIT_POPCNT { return "popcnt" }
	if op == MOP_BIT_CLZ { return "clz" }
	if op == MOP_BIT_CTZ { return "ctz" }
	if op == MOP_FABS { return "fabs" }
	if op == MOP_FSQRT { return "fsqrt" }
	if op == MOP_FFLOOR { return "ffloor" }
	if op == MOP_FCEIL { return "fceil" }
	if op == MOP_FTRUNC { return "ftrunc" }
	if op == MOP_FIELD_GET { return "field.get" }
	if op == MOP_ADD { return "add" }
	if op == MOP_SUB { return "sub" }
	if op == MOP_MUL { return "mul" }
	if op == MOP_DROP { return "drop" }
	if op == MOP_MAP_UPDATE { return "map.update" }
	if op == MOP_LIST_SORT_CMP { return "list.sort_cmp" }
	if op == MOP_STACK_LOW { return "stack.low" }
	if op == MOP_TASK_GROW { return "task.grow" }
	if op == MOP_UNWINDING { return "unwinding" }
	if op == MOP_ADD_CHK { return "add.chk" }
	if op == MOP_SUB_CHK { return "sub.chk" }
	if op == MOP_MUL_CHK { return "mul.chk" }
	if op == MOP_DIV_CHK { return "div.chk" }
	if op == MOP_MOD_CHK { return "mod.chk" }
	if op == MOP_CMP_EQ { return "cmp.eq" }
	if op == MOP_CMP_NE { return "cmp.ne" }
	if op == MOP_CMP_LT { return "cmp.lt" }
	if op == MOP_CMP_LE { return "cmp.le" }
	if op == MOP_CMP_GT { return "cmp.gt" }
	if op == MOP_CMP_GE { return "cmp.ge" }
	if op == MOP_AND { return "and" }
	if op == MOP_OR { return "or" }

	return "op"
}

fn format_inst(module &MirModule, f &MirFunc, id UInt32) String {
	i := id.to_int()
	op := f.ops[i]
	a := f.a[i]
	b := f.b[i]
	if op == MOP_ICONST { return f"v{id} = iconst {f.ints[a.to_int()]}" }
	if op == MOP_BCONST { return f"v{id} = bconst {a}" }
	if op == MOP_LOCAL_LOAD { return f"v{id} = load l{a}" }
	if op == MOP_LOCAL_STORE { return f"store l{a}, v{b}" }
	if op == MOP_BLOCK_PARAM { return f"v{id} = param {a}: {type_display(f.tys[i])}" }
	if op == MOP_NEG_CHK { return f"v{id} = neg.chk v{a}" }
	if op == MOP_NOT { return f"v{id} = not v{a}" }

	if op == MOP_CALL {
		callee := module.funcs[a.to_int()].name
		ex := b.to_int()
		argc := f.extra[ex].to_int()
		args := (0..argc).map(k => f"v{f.extra[ex + 1 + k]}")
		return f"v{id} = call @{callee}({args.join(", ")})"
	}

	return f"v{id} = {op_name(op)} v{a}, v{b}"
}

// The values an edge passes, as `(v1, v2)`; nothing when it passes none.
fn format_args(args &List[UInt32]) String {
	if args.is_empty() { return "" }
	return f"({args.map(v => f"v{v}").join(", ")})"
}

export fn print_mir(module &MirModule) String {
	var lines = List[String]()

	for f in module.funcs {
		lines.append(
			f"fn @{f.name}({f.param_count} params) -> {type_display(f.ret_type)} \{"
		)

		for b_idx in 0..f.blocks.length().to_int_wrapping() {
			blk := f.blocks[b_idx]
			lines.append(f"  bb{b_idx}:")
			for id in blk.insts {
				lines.append(f"    {format_inst(module, f, id)}")
			}

			t := blk.term.to_int()
			top := f.ops[t]

			if top == MOP_JMP {
				lines.append(
					f"    jmp bb{f.a[t]}{format_args(edge_args_of(f, blk.term, 0))}"
				)
			} else if top == MOP_BRIF {
				ex := f.b[t].to_int()
				then_args := format_args(edge_args_of(f, blk.term, 0))
				else_args := format_args(edge_args_of(f, blk.term, 1))
				lines.append(
					f"    brif v{f.a[t]}, bb{f.extra[ex]}{then_args}, bb{f.extra[ex + 1]}{else_args}"
				)
			} else if top == MOP_RET {
				if f.a[t] == MIR_NONE {
					lines.append("    ret")
				} else {
					lines.append(f"    ret v{f.a[t]}")
				}
			}
		}

		lines.append("}")
	}

	return lines.join("\n")
}
