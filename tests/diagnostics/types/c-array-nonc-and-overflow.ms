// conform: tags=testing,tier-core
// conform: phase=check

extern fn bad_arr(x Array[String, 1]) Void

extern fn overflow_arr(x Array[Array[Int, 65536], 8192]) Void

fn main() Void {
	return
}
