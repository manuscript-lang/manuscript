// Unit tests for Bucket E HIR diagnostics: literal/contract match patterns,
// unused pattern and nested-fn bindings, match shadowing, for-destructuring,
// duplicate parameters/receiver methods, generic defaults, const inference/types,
// Map.set hint, Result generic method value, and field mutation path/span.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir from "./check_project.ms",
	HirModule from "./hir.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn check_src(src String) HirModule {
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
				source: src.clone(),
				ast: parse(0, src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			)
		],
		topo_order: [0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	return check_project_hir(graph)
}

test "literal match arms, contract patterns, unused bindings, and match shadowing" {
	lit_m := check_src(
		"fn f() Int {\n\treturn match 2 {\n\t\tx => x\n\t\tnull => 0\n\t}\n}\n"
	)
	expect_true(
		lit_m.diags.any(
			d => (
				d.code == "MS3070"
				and d.message.contains(
					"a match on Int takes literal arms"
				)
			)
		)
	)?
	expect_true(
		lit_m.diags.any(
			d => (
				d.code == "MS3070"
				and d.message.contains(
					"a literal arm has no payload to bind"
				)
			)
		)
	)?
	expect_true(
		lit_m.diags.any(
			d => (
				d.code == "MS3050"
				and d.message.contains("non-exhaustive match on Int")
			)
		)
	)?

	contract := check_src(
		"interface Named {\n\tfn name() String\n}\nfn f(item Named) String {\n\tmatch item {\n\t\tCircle.Big(v) => return \"bad\"\n\t\t_ => return item.name()\n\t}\n}\n"
	)
	expect_true(
		contract.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains(
					"contract pattern requires a concrete type or enum"
				)
			)
		)
	)?

	unread_fn := check_src("fn f() Void {\n\tfn g() Void {\n\t\treturn\n\t}\n}\n")
	expect_true(
		unread_fn.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains("local binding g is never read")
			)
		)
	)?

	unread_pat := check_src(
		"enum F { NotFound }\nenum E { Pair(a F, b F) }\nfn f(v E) Int {\n\tmatch v {\n\t\tPair(payload, NotFound) => return 1\n\t}\n}\n"
	)
	expect_true(
		unread_pat.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains(
					"local binding payload is never read"
				)
			)
		)
	)?

	shadow := check_src(
		"fn f(value Int?) Int {\n\tmatch value {\n\t\tvalue => return value\n\t\tnull => return 0\n\t}\n}\n"
	)
	expect_true(
		shadow.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains(
					"binding value shadows an outer binding"
				)
			)
		)
	)?
}

test "for destructuring reports positional and record shape errors without bogus Int64 range errors" {
	for_ds := check_src(
		"fn f() Void {\n\tnums := [1, 2]\n\tfor [a, b] in nums {\n\t\tprint(a)\n\t}\n\tfor {x} in [[1, 2]] {\n\t\tprint(x)\n\t}\n}\n"
	)
	expect_true(
		for_ds.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains(
					"positional binding requires a list"
				)
			)
		)
	)?
	expect_true(
		for_ds.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains("type binding requires a type")
			)
		)
	)?
	expect_true(
		not for_ds.diags.any(
			d => d.message.contains(
				"Int literal is outside signed 64-bit range"
			)
		)
	)?
}

test "duplicate params, duplicate receiver methods, and generic defaults report exact codes" {
	dup_param := check_src("fn f(a Int, a Int) Int => a\n")
	expect_true(
		dup_param.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains("duplicate parameter or field a")
			)
		)
	)?

	dup_meth := check_src(
		"type T { n Int }\nfn T.f() Int => 1\nfn T.f() Int => 2\nfn main() Void { print(T(1).f()) }\n"
	)
	expect_true(
		dup_meth.diags.any(
			d => d.code == "MS3000" and d.message.contains(
				"duplicate operation f"
			)
		)
	)?
	expect_true(
		dup_meth.diags.any(
			d => d.code == "MS2001" and d.message.contains(
				"ambiguous member f on T"
			)
		)
	)?

	gen_fn_def := check_src("fn f[T](value T = 3) T => value\n")
	expect_true(
		gen_fn_def.diags.any(
			d => d.code == "MS3001" and d.message.contains(
				"expected T, found Int"
			)
		)
	)?

	gen_field_def := check_src("type Box[T] {\n\tvalue T = 1\n}\n")
	expect_true(
		gen_field_def.diags.any(
			d => d.code == "MS3001" and d.message.contains(
				"expected T, found Int"
			)
		)
	)?
}

test "const inference/unknown type, Map.set hint, Result.map value, and self.field mutation path" {
	const_empty := check_src("unknown := []\norder OrderId := 1\n")
	expect_true(
		const_empty.diags.any(
			d => (
				d.code == "MS3080"
				and d.message.contains("cannot infer list element type")
			)
		)
	)?
	expect_true(
		const_empty.diags.any(
			d => d.code == "MS2001" and d.message.contains(
				"unknown type OrderId"
			)
		)
	)?

	map_set := check_src("fn f() Void {\n\tm := Map[String, Int]()\n\tm.set(1, 2)\n}\n")
	expect_true(
		map_set.diags.any(
			d => (
				d.code == "MS2001"
				and d.message.contains(
					"unknown or ambiguous member set on Map[String, Int]"
				)
			)
		)
	)?

	res_map := check_src(
		"fn f(held Int!Error) Bool {\n\tg := held.map\n\treturn g(m => m + 1).is_ok()\n}\n"
	)
	expect_equal(res_map.diags.length(), 1)?
	expect_equal(res_map.diags[0].code, "MS3000")?
	expect_true(
		res_map.diags[0].message.contains(
			"a generic method value requires explicit specialization"
		)
	)?

	recv_mut := check_src(
		"type Counter {\n\tcount Int\n}\nfn Counter.bump() Void {\n\tself.count += 1\n}\n"
	)
	expect_equal(recv_mut.diags.length(), 1)?
	expect_true(recv_mut.diags[0].message.contains("cannot change `self.count`"))?
}
