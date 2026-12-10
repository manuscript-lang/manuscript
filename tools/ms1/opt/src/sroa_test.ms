import (
	expect_equal from "@std/test/test.ms",

	promote_module_locals from "./ssa.ms",
	MIR_TY_INT,
	MIR_TY_STRUCT_BASE,
	MOP_FIELD_ADDR,
	MOP_ICONST,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_PTR_LOAD,
	MOP_RET,
	MOP_STRUCT_INIT,
	MirFunc,
	MirModule,
	MirStruct,
	mir_func_new from "@mir/mir.ms",
	verify_mir from "@mir/verify.ms",
)

// `fn pair() Int`: a record `{ x Int, y Int }` in local 0 is built whole and its second
// field is read through the local's address. `escapes` hands the address to `ret`.
fn pair_module(escapes Bool) MirModule {
	rec := MIR_TY_STRUCT_BASE
	var f = mir_func_new("pair", true, 0, [rec], MIR_TY_INT)
	sp := f.spans[0].clone()
	entry := f.new_block()
	one := f.emit(entry, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	two := f.emit(entry, MOP_ICONST, MIR_TY_INT, f.add_int(2), 0, sp.clone())
	ex := f.push_extra(2)
	void f.push_extra(one)
	void f.push_extra(two)

	init := f.emit(entry, MOP_STRUCT_INIT, rec, 0, ex, sp.clone())
	void f.emit(entry, MOP_LOCAL_STORE, 0, 0, init, sp.clone())

	addr := f.emit(entry, MOP_LOCAL_ADDR, rec, 0, 0, sp.clone())

	if escapes {
		f.terminate(entry, MOP_RET, addr, 0, sp)
	} else {
		fa := f.emit(entry, MOP_FIELD_ADDR, MIR_TY_INT, addr, 1, sp.clone())
		v := f.emit(entry, MOP_PTR_LOAD, MIR_TY_INT, fa, 0, sp.clone())
		f.terminate(entry, MOP_RET, v, 0, sp)
	}

	return MirModule(funcs: [f], structs: [MirStruct("Pair", [MIR_TY_INT, MIR_TY_INT])])
}

fn count_op(f &MirFunc, op UInt8) Int {
	var n = 0
	for blk in f.blocks {
		for id in blk.insts {
			if f.ops[id.to_int()] == op { n += 1 }
		}
	}
	return n
}

test "a record read through its address becomes its field values" {
	var m = pair_module(false)
	promote_module_locals(m)

	f := m.funcs[0].clone()
	expect_equal(verify_mir(m).length(), 0)?
	expect_equal(count_op(f, MOP_LOCAL_ADDR), 0)?
	expect_equal(count_op(f, MOP_FIELD_ADDR), 0)?
	expect_equal(count_op(f, MOP_PTR_LOAD), 0)?
	expect_equal(count_op(f, MOP_LOCAL_LOAD), 0)?
	expect_equal(count_op(f, MOP_LOCAL_STORE), 0)?
}

test "a record whose address escapes stays a slot" {
	var m = pair_module(true)
	promote_module_locals(m)

	f := m.funcs[0].clone()
	expect_equal(count_op(f, MOP_LOCAL_ADDR), 1)?
	expect_equal(count_op(f, MOP_LOCAL_STORE), 1)?
}
