// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import Ptr, list_ptr from "@std/c.ms"

extern type BadPtrField {
	s Ptr[String]?
	deep Ptr[Ptr[Ptr[Int32]]?]?
}

extern type ArrBox {
	vals[4] Int32
}

extern fn bad_ptr_param(p Ptr[String]) Void

extern fn bad_ptr_ret() Ptr[String]?

extern fn deep_nonnull_param(p Ptr[Ptr[Ptr[Int32]]?]) Void

extern fn deep_nonnull_ret() Ptr[Ptr[Ptr[Int32]]?]?

extern fn bad_move(move x Int32) Void

extern fn bad_hold(hold x Int32) Void

extern fn bad_null_default(p Ptr[Int32]? = null) Void

extern fn take_void(p Ptr[Void]) Void

export fn main() Int {
	box := ArrBox(vals: [1, 2, 3, 4])
	box.vals[0] = 9

	var bad_list List[Ptr[Ptr[Int32]]?] = []
	take_void(list_ptr(bad_list).cast[Void]())
	return 0
}
