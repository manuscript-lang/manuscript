// The checker's type of the expression written at a source span: the rules that ask
// what a receiver is (`s.length() == 0` on a String) read it here, as the C lint reads
// the type facts of the checked program (src/tooling/lint.c).
import (
	HK_CALL, HK_EXPR_STMT, HK_LOCAL_DEF, HirFunc, HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	TY_ENUM_BASE, TY_ERROR, TY_STRUCT_BASE from "@hir/types.ms",
)

// The type of the last HIR node written at each span of one source file, as shown. The
// checker gives every node it builds for an expression (an inlined standard function,
// a conversion) the span of the expression, and the last one is its value.
export type TypeIndex {
	names Map[Int, String]
	// The checker's type id of the same node; rules decide on this, not on `names`.
	ids Map[Int, UInt32] = Map[Int, UInt32]()
	tags Map[Int, UInt8] = Map[Int, UInt8]()
	// The function each call written at a span calls, and the function each declaration
	// written at a span declares, by function id.
	callees Map[Int, UInt32] = Map[Int, UInt32]()
	decls Map[Int, UInt32] = Map[Int, UInt32]()
	// The project's enums by shown name: their case names and, per case, the shown type
	// of each payload field; and every struct and enum name.
	cases Map[String, List[String]] = Map[String, List[String]]()
	payloads Map[String, List[List[String]]] = Map[String, List[List[String]]]()
	type_names Set[String] = Set[String]()
	// The type ids of the standard library's `Promise[T]` instances, a struct to the
	// checker.
	promises Set[UInt32] = Set[UInt32]()
	// The type names (without type arguments) that a `move` method `close() T!` ends
	// and that also have a `flush() T!` or `commit() T!`: the method each needs before
	// it ends.
	unflushed Map[String, String] = Map[String, String]()
}

fn span_key(start, end UInt32) Int => start.to_int() * 4294967296 + end.to_int()

// A no-argument method that returns a Result: its receiver's type name without
// arguments and its name. `m0__Sink__flush` is `Sink`, `flush`.
type ResultMethod {
	owner, name String
}

fn result_method(hir HirModule, func HirFunc) ResultMethod? {
	if (
		func.param_types.length() != 1
		or not type_show(hir, func.ret_type).ends_with("!")
	) { return null }

	pieces := func.name.split("__")
	if pieces.length() < 3 { return null }

	shown := type_show(hir, func.param_types[0])
	base := shown.index_of("[") or shown.length()
	return ResultMethod(
		shown.slice(0, base).clone(),
		pieces[pieces.length() - 1].clone(),
	)
}

// The type names (without type arguments) that a `move` method `close()` returning a
// Result ends.
export fn closer_types(hir HirModule) Set[String] {
	var closers = Set[String]()

	for func in hir.funcs {
		found := result_method(hir, func)
		if found != null and func.recv_move and found.name == "close" {
			closers.add(found.owner.clone())
		}
	}

	return closers
}

fn unflushed_methods(hir HirModule) Map[String, String] {
	var methods = Map[String, String]()

	for func in hir.funcs {
		found := result_method(hir, func)
		if found == null { continue }

		if found.name == "flush" {
			methods[found.owner.clone()] = "flush"
		} else if found.name == "commit" and not methods.contains(found.owner) {
			methods[found.owner.clone()] = "commit"
		}
	}

	var result = Map[String, String]()

	for owner in closer_types(hir) {
		method := methods.get(owner)
		if method != null { result[owner.clone()] = method.clone() }
	}

	return result
}

// One index per module of the checked project, by module index.
export fn type_indexes(hir HirModule) List[TypeIndex] {
	var cases = Map[String, List[String]]()
	var payloads = Map[String, List[List[String]]]()
	var type_names = Set[String]()
	var promises = Set[UInt32]()
	var unflushed = unflushed_methods(hir)
	for sid in 0..hir.structs.length() {
		id := TY_STRUCT_BASE + (sid.to_uint32() or 0)
		shown_name := type_show(hir, id)
		type_names.add(shown_name.clone())
		if shown_name.starts_with("Promise[") { promises.add(id) }
	}

	for eid in 0..hir.enums.length() {
		def := hir.enums[eid]
		name := type_show(hir, TY_ENUM_BASE + (eid.to_uint32() or 0))
		type_names.add(name.clone())
		cases[name.clone()] = def.case_names.clone()
		payloads[name] = def.case_field_types.map(
			fields => fields.map(ty => type_show(hir, ty))
		)
	}

	var files = List[TypeIndex]()
	var shown = Map[Int, String]()

	for i in 1..hir.tags.length() {
		span := hir.spans[i]
		while files.length() <= span.file.to_int() {
			files.append(
				TypeIndex(
					Map[Int, String](),
					cases: cases.clone(),
					payloads: payloads.clone(),
					type_names: type_names.clone(),
					promises: promises.clone(),
					unflushed: unflushed.clone(),
				)
			)
		}

		key := span_key(span.start, span.end)

		// A statement shares its span with the expression it holds, whose type is the
		// one the rules want: a temporary bound after the expression (as one is for a
		// call with defaulted arguments) is a statement too.
		tag := hir.tags[i]
		if span.end > span.start and tag != HK_EXPR_STMT and tag != HK_LOCAL_DEF {
			ty := hir.tys[i].to_int()
			if not shown.contains(ty) { shown[ty] = type_show(hir, hir.tys[i]) }
			files[span.file.to_int()].names[key] = shown[ty].clone()
			files[span.file.to_int()].ids[key] = hir.tys[i]
			files[span.file.to_int()].tags[key] = hir.tags[i]
			if hir.tags[i] == HK_CALL {
				files[span.file.to_int()].callees[key] = hir.a[i]
			}
		}
	}

	for fn_id in 0..hir.funcs.length() {
		span := hir.funcs[fn_id].span
		while files.length() <= span.file.to_int() {
			files.append(
				TypeIndex(
					Map[Int, String](),
					cases: cases.clone(),
					payloads: payloads.clone(),
					type_names: type_names.clone(),
					promises: promises.clone(),
					unflushed: unflushed.clone(),
				)
			)
		}
		files[span.file.to_int()].decls[span_key(span.start, span.end)] = (
			fn_id.to_uint32()
			or 0
		)
	}

	return files
}

// The type written `[start, end)` as the checker shows it, or "" when it recorded none.
export fn type_at(index TypeIndex, start, end UInt32) String {
	return (index.names.get(span_key(start, end)) or "").clone()
}

// The checker's type id of the last HIR node written `[start, end)`, or `TY_ERROR` when
// it recorded none.
export fn type_id_at(index TypeIndex, start, end UInt32) UInt32 {
	return index.ids.get(span_key(start, end)) or TY_ERROR
}

// The kind of the last HIR node written `[start, end)`, or 0 when the checker recorded
// none.
export fn tag_at(index TypeIndex, start, end UInt32) UInt8 {
	return index.tags.get(span_key(start, end)) or 0
}

// The function the call written `[start, end)` calls, or `none`.
export fn callee_at(index TypeIndex, start, end UInt32) UInt32? {
	return index.callees.get(span_key(start, end))
}

// The function declared at `[start, end)`, or `none`.
export fn decl_at(index TypeIndex, start, end UInt32) UInt32? {
	return index.decls.get(span_key(start, end))
}
