// conform: tags=formatter,parser,tier-core
// conform: phase=parse
import (
	/* keep */
	panic from "@std/core.ms",
)

fn chain_with_comment(xs &List[Int]) UInt64 {
	return (
		xs
		/* keep */
		.length()
	)
}
// expect-format: unchanged
