// conform: tags=testing,tier-core
// conform: phase=check
extern fn read_values() Map[String, Int]

export fn main() Int {
	return 0
}
// expect-error: MS3000 3:25 extern result has type Map, which cannot cross the native boundary; an extern returns sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them, or Void
