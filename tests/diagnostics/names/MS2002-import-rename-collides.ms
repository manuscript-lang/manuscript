// conform: tags=modules,diagnostics
// conform: phase=check
import (
	parse as clash from "@std/data/csv.ms",
	stringify as clash from "@std/data/toml.ms",
)

export fn main() Int {
	return 0
}
// expect-error: MS2002 5:18 import clash collides with another clash in this module; rename one with 'import stringify as other_name from ...'
