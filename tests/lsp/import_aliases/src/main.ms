import (
	path as lexical_path from "@std/os/path.ms",

	add as sum_alias, choose as pick from "./math.ms",
)

fn main() Void {
	void sum_alias(1, 2)
	void pick(10, 20)
	void lexical_path("a/b")
}
