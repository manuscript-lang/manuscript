// conform: tags=testing,tier-core
// conform: phase=check
import Ptr from "@std/c.ms"

type NormalType {
	bad [4]Int32
}

extern type ZeroLen {
	empty [0]UInt8
}

extern type NonNullPtrArr {
	ptrs [2]Ptr[Int32]
}

extern type NonCArr {
	names [2]String
}

extern type Small {
	vals [4]Int32
}

fn bad_param(x [4]Int32) Void {
	_x := x
}

fn main() Void {
	_s := Small(vals: [1, 2])
}
