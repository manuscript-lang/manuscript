// Checker tests that need the real standard library: closures over lists, lazy
// defaults,
// `Map.filter` and the `Equal` interface are declared there, which a one-module
// `check_ast` cannot see.
import (
	expect_equal, expect_false, expect_true from "@std/test/test.ms",

	check_source_with_std from "./check_with_std.ms",
	HK_LOCAL_ADDR from "@hir/hir.ms",
)

// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.system.read
fn std_diag_lines(src &String) List[String] {
	hir := check_source_with_std(src)
	return hir.diags.map(d => f"{d.code}: {d.message}")
}

test "closures that mutate captured var locals borrow them via field_borrows and local_is_ptr" {
	src := """
		fn main() Int {
			var xs = ["hello"]
			grow := () => {
				xs.append("more")
			}
			grow()
			size := () => xs.length()
			return size()
		}
	"""
	hir := check_source_with_std(src)
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	// First env struct (grow) borrows xs; second env struct (size) does not.
	envs := hir.structs.filter(s => s.name.starts_with("__env"))
	expect_equal(envs.length(), 2)?
	expect_equal(envs[0].field_borrows, [true])?
	expect_equal(envs[1].field_borrows, [])?

	// grow's lambda marks its captured xs local as local_is_ptr.
	lambdas := hir.funcs.filter(f => f.name.contains("__lam_"))
	expect_true(lambdas.any(f => f.local_is_ptr.contains(true)))?
}

test "lazy default preserves var local and var field pointer semantics" {
	src := """
		type Box {
			values List[Int]
		}

		fn stopped(var values List[Int], extra Int = values.length()) Int {
			return extra
		}

		fn call_local() Int {
			var values = [1, 2]
			return stopped(values)
		}

		fn call_field() Int {
			var box = Box([1, 2, 3])
			return stopped(box.values)
		}
	"""
	hir := check_source_with_std(src)
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	// Bare var local must NOT create a value-typed `__values` temp.
	local_fn := hir.funcs.find(f => f.name.ends_with("call_local"))
	expect_true(local_fn != null)?
	if local_fn != null {
		expect_false(local_fn.local_names.contains("__values"))?
	}

	// Non-local var place (`box.values`) creates a pointer temp
	// (`local_is_ptr == true`,
	// `local_mut == true`) and passes it via `HK_LOCAL_ADDR`.
	field_fn := hir.funcs.find(f => f.name.ends_with("call_field"))
	expect_true(field_fn != null)?

	if field_fn != null {
		tmp_idx := (
			field_fn.local_names.find_index(n => n == "__values")
			or 18446744073709551615
		).to_int_wrapping()
		expect_true(tmp_idx >= 0)?
		expect_true(field_fn.local_is_ptr[tmp_idx])?
		expect_true(field_fn.local_mut[tmp_idx])?

		var saw_addr = false
		for n in 1..hir.tags.length().to_int_wrapping() {
			if (
				hir.tags[n] == HK_LOCAL_ADDR
				and hir.lhs(n.to_uint32() or 0).to_int() == tmp_idx
			) {
				saw_addr = true
			}
		}
		expect_true(saw_addr)?
	}
}

test "null assigned to interface reports MS3080" {
	src := """
		fn main() Void {
			r Equal := null
			void r
		}
	"""
	diags := std_diag_lines(src)
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].contains("MS3080"))?
	expect_true(diags[0].contains("cannot infer the type of null"))?
}

test "expression lambda return mismatch and error-param non-cascade" {
	src_ret := """
		fn wrong(value Map[String, Int]) Void {
			output := value.filter((k, n) => n)
			void output
		}
	"""
	r_diags := std_diag_lines(src_ret)
	expect_true(r_diags.any(
		d => (
			d.contains("MS3001")
			and d.contains("expected Bool, found Int (in the return value)")
		)
	))?

	src_err := """
		fn f() Int {
			g := fn(x) Int => x + 1
			h := x => x + 1
			return g(1) + h(2)
		}
	"""
	e_diags := std_diag_lines(src_err)
	expect_equal(e_diags.length(), 2)?
	expect_true(e_diags.all(
		d => (
			d.contains("MS3080") and d.contains("cannot infer callback parameter x")
		)
	))?
}

test "a call result that owns a resource and is borrowed gets a receiver local" {
	src := """
		type Res {
			n Int
		}

		fn move Res.close() Void {
			void self.n
		}

		fn Res.me() &Res => self

		fn make() Res => Res(n: 1)

		fn run() Int => make().me().n
	"""
	hir := check_source_with_std(src)
	expect_equal(hir.diags.length(), 0)?

	run := hir.funcs.filter(f => f.name.ends_with("__run"))[0]
	expect_true(run.local_names.any(n => n.starts_with("__recv_")))?
}

test "a temporary resource receiver in a block gets exactly one receiver local" {
	src := """
		type Res {
			n Int
		}

		fn move Res.close() Void {
			void self.n
		}

		fn Res.me() &Res => self

		fn make() Res => Res(n: 1)

		fn run() Void {
			x := make().me().n
			void x
		}
	"""
	hir := check_source_with_std(src)
	expect_equal(hir.diags.length(), 0)?

	// The flow stage decides where the temporary closes; the checker only names it
	// once.
	run := hir.funcs.filter(f => f.name.ends_with("__run"))[0].clone()
	expect_equal(run.local_names.filter(n => n.starts_with("__recv_")).length(), 1)?
}
