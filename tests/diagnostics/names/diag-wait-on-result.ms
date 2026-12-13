// conform: tags=diagnostics,tier-core
// conform: phase=check
import open from "@std/os/fs.ms"

export fn main() Int! {
	f := open("a").wait()?
	f.close()?
	return 0
}
// expect-error: MS2001 6:20 unknown or ambiguous member wait on FileHandle!; run 'ms search Result' to see its members
// expect-fix: 6:19-6:26 ""
// expect-error: MS3001 8:12 expected Int!, found Int (in the return value)
