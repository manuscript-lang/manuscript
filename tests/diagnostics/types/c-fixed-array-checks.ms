// conform: tags=testing,tier-core
// conform: phase=check
import Ptr from "@std/c.ms"

type NormalType {
	bad Array[String, 4]
}

extern type ZeroLen {
	empty Array[UInt8, 0]
}

extern type NonNullPtrArr {
	ptrs Array[Ptr[Int32], 2]
}

extern type NonCArr {
	names Array[String, 2]
}

extern type Small {
	vals Array[Int32, 4]
}

fn bad_param(x Array[String, 4]) Void {
	_x := x
}

fn main() Void {
	_s := Small(vals: [1, 2])
}
