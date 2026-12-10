import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	check_ast from "@hir/check.ms",
	build_line_table from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
)

fn check_src(src &String) List[String] {
	hir := check_ast(parse(0, src))
	tables := [build_line_table(src)]
	own := check_ownership(hir, tables, [src.clone()])
	return own.diags.map(d => d.message.clone())
}

fn check_spans(src &String) List[String] {
	hir := check_ast(parse(0, src))
	tables := [build_line_table(src)]
	own := check_ownership(hir, tables, [src.clone()])

	return own.diags.map(
		d => {
			pos := tables[0].line_col(d.span.start)
			return f"{pos.line}:{pos.column} {d.message}"
		}
	)
}

test "borrowed trim result from parameter or split piece requires hold" {
	src := """
		fn direct(text String) String {
			return text.trim()
		}

		fn of_piece(text String) String {
			parts := text.split(",")
			return parts[0].trim()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(
		msgs[0].contains(
			"the result is a part of `text`, so the signature must say `hold` for it"
		)
	)?
	expect_true(
		msgs[1].contains(
			"the result is a part of `text`, so the signature must say `hold` for it"
		)
	)?
}

test "lent collection and string views cannot be kept in record or returned or mutated" {
	src := """
		type Row {
			fields List[String]
		}

		fn keep(line String) Row {
			return Row(line.split(" "))
		}

		fn kept_keys(m Map[String, Int]) List[String] {
			return m.keys()
		}

		fn kept_values(m Map[String, Int]) List[Int] {
			return m.values()
		}

		fn kept_lines(text String) List[String] {
			return text.lines()
		}

		fn borrowed_keys(hold m Map[String, Int]) &List[String] {
			return m.keys()
		}

		fn mutate_keys(m Map[String, Int]) Int {
			var table = m.clone()
			names := table.keys()
			table["x"] = 1
			return names.length()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 5)?
	expect_true(
		msgs[0].contains(
			"`split` borrows `line`, which this position would keep"
		)
	)?
	expect_true(msgs[1].contains("`keys` borrows `m`, which this position would keep"))?
	expect_true(
		msgs[2].contains("`values` borrows `m`, which this position would keep")
	)?
	expect_true(
		msgs[3].contains(
			"`lines` borrows `text`, which this position would keep"
		)
	)?
	expect_true(msgs[4].contains("cannot change `table` while `names` borrows it"))?
}

test "borrowed map.get entry rejects mutation across remove" {
	src := """
		fn held() Int {
			var m = Map[String, List[Int]]()
			m.add("a", [1, 2, 3])
			x := m.get("a")
			m.remove("a")
			return (x or []).length()
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(msgs[0].contains("cannot change `m` while `x` borrows it"))?
}

test "loop over map keys rejects map mutation and does not duplicate loop-mutate errors" {
	src := """
		fn map_keys() Void {
			var m = Map[String, String]()
			m["a"] = "1"
			for key in m.keys() {
				m["b"] = "2"
			}
		}

		fn list_loop() Void {
			var xs = ["a", "b"]
			for x in xs {
				xs.append(x.clone())
			}
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 2)?
	expect_true(msgs[0].contains("cannot change `m` while the loop at"))?
	expect_true(msgs[1].contains("cannot change `xs` while the loop at"))?
}

test "var cannot take resource field of local var" {
	src := """
		type Marker {
			id Int
		}

		fn move Marker.close() Void {
			void self.id
		}

		type Holder {
			marker Marker
		}

		fn bad() Int {
			var holder = Holder(marker: Marker(id: 1))
			var taken = holder.marker
			return taken.id
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"`var taken` cannot take the resource `holder.marker`: it would leave `holder` with a hole"
		)
	)?
}

test "kept and hold fn-param diagnostics point at parameter span" {
	src := """
		fn store(f fn() Int) fn() Int {
			return f
		}

		fn bad_hold(hold f fn() Int) Int {
			return f()
		}
	"""
	spans := check_spans(src)
	expect_equal(spans.length(), 2)?
	expect_equal(spans[0].slice(0, 5), "1:10 ")?
	expect_equal(spans[1].slice(0, 5), "5:18 ")?
}

test "escaping closure over if-var probe reports once without duplicate" {
	src := """
		type Box {
			name String
		}

		fn bad_closure() fn() String {
			var xs = [Box(name: "hello")]
			if var b = xs[0]? {
				return fn() String {
					return b.name.clone()
				}
			}
			return fn() String {
				return "none"
			}
		}
	"""
	msgs := check_src(src)
	expect_equal(msgs.length(), 1)?
	expect_true(
		msgs[0].contains(
			"this closure outlives the statement but captures `b`, which is borrowed, not owned"
		)
	)?
}
