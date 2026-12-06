// conform: tags=types,diagnostics,tier-core
// conform: phase=check
// A C struct crosses by value only up to 16 bytes, the size C passes in registers;
// a bigger one goes through a Ptr.
import Ptr from "@std/c.ms"

extern type Box {
	min_x, min_y, max_x Float
}

extern type Pair {
	a, b Int64
}

extern fn box_area(box Box) Float

extern fn box_make(size Float) Box

extern fn box_fill(box Ptr[Box], pair Pair) Pair

export fn main() Int {
	return 0
}
// expect-error: MS3000 15:20 extern fn box_area passes parameter box as C struct Box by value, but it is 24 bytes; a C struct crosses by value only up to 16 bytes, and a bigger one goes through a Ptr[Box]
// expect-error: MS3000 17:32 extern fn box_make returns C struct Box by value, but it is 24 bytes; a C struct crosses by value only up to 16 bytes, and a bigger one goes through a Ptr[Box]
