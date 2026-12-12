// conform: tags=diagnostics,modules,parser
// conform: phase=parse
import * from "@std/math/math.ms"
// expect-error: MS1000 3:8-3:9 wildcard imports are unsupported; bind a namespace with 'import * as name from "./module.ms"' or import individual exports with 'import Name, OtherName from "./module.ms"'
// expect-format-exit: 1
