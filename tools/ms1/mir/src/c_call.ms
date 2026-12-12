// How a call to C passes its operands, decided once for both backends: the extension of
// narrow integers, and how a C struct (an `extern type` with fields) crosses by value
// under the platform's C ABI (System V x86-64, AAPCS64, Win64). A backend only maps the
// parts it is given.
import (
	MIR_TY_BOOL, MIR_TY_FLOAT32, MIR_TY_FLOAT64, MIR_TY_INT16, MIR_TY_INT32,
	MIR_TY_INT8, MIR_TY_NULLABLE_BASE, MIR_TY_STRUCT_BASE, MIR_TY_UINT16, MIR_TY_UINT32,
	MIR_TY_UINT8, MirFunc, MirModule
) from "./mir.ms"

export C_EXT_NONE Int := 0
export C_EXT_ZERO Int := 1
export C_EXT_SIGN Int := 2

// The extension a C callee expects of a scalar narrower than 32 bits: the caller
// widens it, as clang assumes on x86-64 and Apple arm64 requires.
export fn c_ext(ty UInt32) Int {
	if ty == MIR_TY_BOOL or ty == MIR_TY_UINT8 or ty == MIR_TY_UINT16 {
		return C_EXT_ZERO
	}
	if ty == MIR_TY_INT8 or ty == MIR_TY_INT16 { return C_EXT_SIGN }

	return C_EXT_NONE
}

// The C ABIs the classifier knows (`MirModule.c_abi`).
export C_ABI_SYSV Int := 0
export C_ABI_AAPCS64 Int := 1
export C_ABI_WIN64 Int := 2
// AAPCS64 with Apple's stack: each stack argument takes only its own size.
export C_ABI_APPLE_ARM64 Int := 3
// One register's worth of a struct: these bits, read from (or written to) the struct's
// bytes at an offset. A float part may carry two floats' bits (System V packs them
// into one SSE register).
export C_PART_I8 Int := 0
export C_PART_I16 Int := 1
export C_PART_I32 Int := 2
export C_PART_I64 Int := 3
export C_PART_F32 Int := 4
export C_PART_F64 Int := 5

// Bytes of a part in memory.
export fn c_part_size(kind Int) Int {
	if kind == C_PART_I8 { return 1 }
	if kind == C_PART_I16 { return 2 }
	if kind == C_PART_I32 or kind == C_PART_F32 { return 4 }

	return 8
}

fn is_float_part(kind Int) Bool => kind == C_PART_F32 or kind == C_PART_F64

// How a parameter or result crosses.
export C_PASS_PLAIN Int := 0  // not a struct: as any other extern operand
export C_PASS_PARTS Int := 1  // one per part: in registers, or on the stack when `memory`
export C_PASS_ADDRESS Int := 2  // the address of a copy the caller makes
export C_PASS_SRET Int := 3  // a result written through a hidden pointer the caller passes

// The C layout of a struct: its size and alignment, and each leaf scalar's part kind
// and offset, nested structs flattened in field order.
export type CLayout {
	size, align Int
	leaves, offsets List[Int]
}

export type CArg {
	pass Int = C_PASS_PLAIN
	// C passes it on the stack: see `c_operand_order`.
	memory Bool = false
	parts, part_offsets List[Int] = []
	// The struct's C layout; the copy area is `size` rounded up to 16 (`c_area_bytes`).
	size Int = 0
	align Int = 1
}

// The classification of an extern's parameters and result, and the registers left
// free after them.
export type CSig {
	params List[CArg]
	ret CArg
	free_ints, free_floats Int = 0
}

// The order a back end passes the parameters of `sig` in: their indices, and -1 where
// it passes one unused filler per register left free (`free_ints` I64s, then
// `free_floats` F64s). C may put a struct on the stack while a later operand still
// takes a free register, but a back end assigns registers and stack slots in
// parameter order; so every operand that is not `memory` goes first, then the
// fillers, then the `memory` ones in order.
export fn c_operand_order(sig &CSig) List[Int] {
	count := sig.params.length().to_int_wrapping()
	var order = (0..count).filter(p => not sig.params[p].memory)
	if order.length().to_int_wrapping() == count { return order }

	order.append(-1)
	order.extend((0..count).filter(p => sig.params[p].memory))
	return order
}

// The bytes of the copy area a struct needs: its size rounded up to 16, so every
// part can read whole.
export fn c_area_bytes(arg &CArg) Int => (arg.size + 15) / 16 * 16

// Whether `ty` is a C struct: an `extern type` with fields, whose fields the checker
// holds to C values, pointers and C structs.
export fn is_c_struct(m &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_STRUCT_BASE or ty >= MIR_TY_NULLABLE_BASE { return false }

	at := (ty - MIR_TY_STRUCT_BASE).to_int()
	return at < m.structs.length().to_int_wrapping() and m.structs[at].c_struct
}

// Whether `ty` is a nullable one-word C pointer (`Ptr[T]?`/`ConstPtr[T]?`): crosses C
// as one 64-bit word where `0` is `null`.
export fn is_nullable_word_struct(m &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_NULLABLE_BASE { return false }

	inner := ty - MIR_TY_NULLABLE_BASE
	if inner < MIR_TY_STRUCT_BASE or is_c_struct(m, inner) { return false }

	at := (inner - MIR_TY_STRUCT_BASE).to_int()
	return at < m.structs.length().to_int_wrapping() and m.structs[at].is_word
}

// The part kind of a C scalar field: sized numbers, Bool (`_Bool`) and C pointers
// (an `extern type` struct, one word).
fn scalar_part(ty UInt32) Int {
	if ty == MIR_TY_BOOL or ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return C_PART_I8 }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return C_PART_I16 }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return C_PART_I32 }
	if ty == MIR_TY_FLOAT32 { return C_PART_F32 }
	if ty == MIR_TY_FLOAT64 { return C_PART_F64 }

	return C_PART_I64
}

fn align_up(n, to Int) Int => (n + to - 1) / to * to

// Lays out `ty` from offset 0, appending its leaves to `out`; returns (size, align).
fn layout_into(m &MirModule, ty UInt32, var out &CLayout) CLayout {
	if not is_c_struct(m, ty) {
		kind := scalar_part(ty)
		size := c_part_size(kind)
		out.leaves.append(kind)
		out.offsets.append(0)
		return CLayout(size, size, [], [])
	}

	st := m.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
	var size = 0
	var align = 1

	for field_ty in st.field_types {
		first := out.offsets.length()

		// Lay the field out at 0 to learn its alignment, then move its leaves.
		inner := layout_into(m, field_ty, out)
		if not st.c_packed {
			size = align_up(size, inner.align)
		}
		for at in first..out.offsets.length() {
			out.offsets[at] += size
		}
		size += inner.size
		if not st.c_packed and inner.align > align { align = inner.align }
	}

	return CLayout(
		if st.c_packed { size } else { align_up(size, align) }, align, [], []
	)
}

// The C layout of `ty`: each field at its natural alignment in declaration order, a
// nested struct aligned and padded as a whole.
export fn c_layout(m &MirModule, ty UInt32) CLayout {
	var out = CLayout(0, 1, [], [])
	whole := layout_into(m, ty, out)
	out.size = whole.size
	out.align = whole.align
	return out
}

// The registers C still assigns while the operands are classified in order, and those
// the operands passed in registers have taken. They differ once C stops using a class
// (AAPCS64's NGRN = 8): the rest stay unused, and the back end fills them so that
// stack operands land on the stack.
type Regs {
	ints, floats Int
	used_ints, used_floats Int = 0
}

fn take(var regs &Regs, ints, floats Int) Void {
	regs.ints -= ints
	regs.floats -= floats
	regs.used_ints += ints
	regs.used_floats += floats
}

fn int_part(bytes Int) Int {
	if bytes <= 1 { return C_PART_I8 }
	if bytes <= 2 { return C_PART_I16 }
	if bytes <= 4 { return C_PART_I32 }

	return C_PART_I64
}

fn add_part(var arg &CArg, kind, offset Int) Void {
	arg.parts.append(kind)
	arg.part_offsets.append(offset)
}

// A struct that no longer fits the registers left goes whole to the stack, in
// eightbytes.
fn to_memory(s &CLayout, var arg &CArg) Void {
	words := (s.size + 7) / 8
	arg.pass = C_PASS_PARTS
	arg.memory = true
	arg.parts = (0..words).map(unused => C_PART_I64)
	arg.part_offsets = (0..words).map(eight => eight * 8)
}

// System V x86-64: up to two eightbytes, each INTEGER when any integer leaf falls in
// it, else SSE.
fn sysv(s &CLayout, var arg &CArg, var regs &Regs, result Bool) Void {
	var ints = 0
	var floats = 0

	for eight in 0..(s.size + 7) / 8 {
		var integer = false
		var end = 0
		var nfloat = 0

		for at in 0..s.leaves.length().to_int_wrapping() {
			if s.offsets[at] / 8 != eight { continue }

			kind := s.leaves[at]

			if is_float_part(kind) { nfloat += 1 } else { integer = true }

			leaf_end := s.offsets[at] + c_part_size(kind) - eight * 8
			if leaf_end > end { end = leaf_end }
		}

		if integer {
			add_part(arg, int_part(end), eight * 8)
			ints += 1
		} else {
			add_part(
				arg, if end <= 4 and nfloat == 1 { C_PART_F32 } else { C_PART_F64 },
				eight * 8
			)
			floats += 1
		}
	}

	arg.pass = C_PASS_PARTS
	if result { return }

	// Later operands still take the free registers.
	if ints > regs.ints or floats > regs.floats {
		to_memory(s, arg)
		return
	}

	take(regs, ints, floats)
}

// AAPCS64: a homogeneous float aggregate of one to four members goes in float
// registers, another struct in one or two integer registers. One that does not fit
// the registers left goes to the stack, and those registers stay unused.
fn aapcs64(s &CLayout, var arg &CArg, var regs &Regs, result, apple Bool) Void {
	count := s.leaves.length()
	var hfa = count >= 1 and count <= 4 and is_float_part(s.leaves[0])
	for at in 1..count {
		if s.leaves[at] != s.leaves[0] { hfa = false }
	}
	arg.pass = C_PASS_PARTS

	if hfa {
		for at in 0..count { add_part(arg, s.leaves[at], s.offsets[at]) }
		if result { return }

		if count.to_int_wrapping() > regs.floats {
			regs.floats = 0

			// Apple packs the members at their own size, as the float parts place them.
			if apple { arg.memory = true } else { to_memory(s, arg) }

			return
		}

		take(regs, 0, count.to_int_wrapping())
		return
	}

	words := (s.size + 7) / 8
	for eight in 0..words { add_part(arg, C_PART_I64, eight * 8) }
	if result { return }

	if words > regs.ints {
		regs.ints = 0
		to_memory(s, arg)
		return
	}

	take(regs, words, 0)
}

// Win64: a struct of 1, 2, 4 or 8 bytes passes as an integer of that size; any other
// by the address of a copy, or as a result through a hidden pointer.
fn win64(s &CLayout, var arg &CArg, result Bool) Void {
	if s.size == 1 or s.size == 2 or s.size == 4 or s.size == 8 {
		arg.pass = C_PASS_PARTS
		add_part(arg, int_part(s.size), 0)
		return
	}

	arg.pass = if result { C_PASS_SRET } else { C_PASS_ADDRESS }
}

fn classify_struct(m &MirModule, ty UInt32, abi Int, var regs &Regs, result Bool) CArg {
	s := c_layout(m, ty)
	var arg = CArg(size: s.size, align: s.align)

	if abi == C_ABI_SYSV {
		sysv(s, arg, regs, result)
	} else if abi == C_ABI_AAPCS64 or abi == C_ABI_APPLE_ARM64 {
		aapcs64(s, arg, regs, result, abi == C_ABI_APPLE_ARM64)
	} else {
		win64(s, arg, result)
	}

	return arg
}

// A parameter that is not a struct takes one float register (a float) or one integer
// register (any other C value); returns false when none is left, so it goes to the
// stack.
fn take_plain(ty UInt32, var regs &Regs) Bool {
	if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
		if regs.floats == 0 { return false }

		take(regs, 0, 1)
		return true
	}

	if regs.ints == 0 { return false }

	take(regs, 1, 0)
	return true
}

// Whether a call of `f` passes or returns a C struct by value under the C ABI: only
// then does it take the path `c_classify` describes.
export fn c_sig_needed(m &MirModule, f &MirFunc) Bool {
	// A call through a `CFn[F]` has no symbol to declare: it states its signature.
	if f.c_indirect { return true }
	if not f.c_abi { return false }
	if is_c_struct(m, f.ret_type) or is_nullable_word_struct(m, f.ret_type) {
		return true
	}

	for p in 0..f.param_count.to_int() {
		pty := f.local_types[p]
		if is_c_struct(m, pty) or is_nullable_word_struct(m, pty) { return true }
	}

	return false
}

// Classifies the parameters and the result of extern `f` under `abi`.
export fn c_classify(m &MirModule, f &MirFunc, abi Int) CSig {
	all := if abi == C_ABI_SYSV { Regs(6, 8) } else { Regs(8, 8) }
	var regs = all.clone()
	var ret = CArg()
	if is_c_struct(m, f.ret_type) {
		ret = classify_struct(m, f.ret_type, abi, regs, true)
	}

	var params List[CArg] = []

	for p in 0..f.param_count.to_int() {
		ty := f.local_types[p]

		if is_c_struct(m, ty) {
			params.append(classify_struct(m, ty, abi, regs, false))
		} else {
			// Win64 assigns registers by position: nothing moves.
			params.append(CArg(memory: abi != C_ABI_WIN64 and not take_plain(ty, regs)))
		}
	}

	return CSig(params, ret, all.ints - regs.used_ints, all.floats - regs.used_floats)
}
