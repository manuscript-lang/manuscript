// conform: tags=modules,stdlib-csv,stdlib-toml,tier-stdlib
// conform: phase=test,parse
import (
	parse from "@std/data/csv.ms",
	parse as parse_toml, stringify as toml_text from "@std/data/toml.ms",
	expect_equal from "@std/test/test.ms",
)

test "two modules export parse" {
	rows := parse("a,b\n1,2\n")?
	expect_equal(rows.length(), 2)?

	table := parse_toml("a = 1")?
	expect_equal(toml_text(table)?.length() > 0, true)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
