// conform: tags=diagnostics,modules
// conform: phase=check
import * as math from "@std/math/math.ms"

fn bad() Void {
	_ := math
	_ := math.not_an_export
}

// expect-error: MS3000 6:10 module namespace math cannot be used as a value; access an export with math.name
// expect-error: MS2002 7:15 module @std/math/math.ms does not export not_an_export
