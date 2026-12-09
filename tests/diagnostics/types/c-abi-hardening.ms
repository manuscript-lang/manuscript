// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import Ptr, list_ptr from "@std/c.ms"

extern type BadPtrField {
	s Ptr[String]?
	deep Ptr[Ptr[Ptr[Int32]]?]?
}

extern type ArrBox {
	vals Array[Int32, 4]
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
	take_void(list_ptr(bad_list))
	return 0
}
// expect-error: MS3000 7:5 field s of C struct BadPtrField has type Ptr[String]?, which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr and other C structs (extern types with fields)
// expect-error: MS3000 8:5 nested C pointer Ptr[Ptr[Ptr[Int32]]?]? must be nullable; write Ptr[Int32]? inside the pointer
// expect-error: MS3000 15:25 extern parameter p has type Ptr[String], which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them
// expect-error: MS3000 17:25 extern result has type Ptr[String]?, which cannot cross the native boundary; an extern returns sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them, or Void
// expect-error: MS3000 19:30 nested C pointer Ptr[Ptr[Ptr[Int32]]?] must be nullable; write Ptr[Int32]? inside the pointer
// expect-error: MS3000 21:30 nested C pointer Ptr[Ptr[Ptr[Int32]]?]? must be nullable; write Ptr[Int32]? inside the pointer
// expect-error: MS3000 23:25 extern parameter x cannot be move; a native borrows its arguments
// expect-error: MS3000 25:25 extern parameter x cannot be hold; a native borrows its arguments
// expect-error: MS3000 27:28 extern parameter p cannot have a default; the native symbol takes every argument
// expect-error: MS3060 33:9 cannot assign through immutable binding box; declare it with 'var box = ...'
// expect-error: MS3000 36:15 `list_ptr` needs a List of C values (sized number, Int, Float, Bool, or nullable Ptr/ConstPtr), not Ptr[Ptr[Int32]]?
