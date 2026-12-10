// conform: tags=diagnostics,generics,tier-stdlib
// conform: phase=check
import CFn from "@std/c.ms"

fn accepted(callback &CFn[fn(Int) Int]) Void { ... }

fn rejected_int(callback &CFn[Int]) Void { ... }

fn rejected_text(callback &CFn[String]) Void { ... }

fn main() Void { ... }
