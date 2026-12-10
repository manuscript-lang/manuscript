// conform: tags=diagnostics,functions,tier-core
// conform: phase=check
// conform: origin=ms_abi.h signature table
extern type Handle

extern fn takes_map(values Map[String, Int]) Void

extern fn returns_optional() Int?

extern fn nested_list(values List[List[Int]]) Void

extern fn fallible() Handle!

extern fn takes_closure(f fn(&Map[String, Int]) Int) Void

extern fn returns_handle(f fn() Handle) Void

extern fn fine(h Handle, data List[Handle], each fn(&Handle, Int8) String) Handle
// expect-error: MS3000 6:21 extern parameter values has type Map, which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them
// expect-error: MS3000 8:30 extern result has type Nullable, which cannot cross the native boundary; an extern returns sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them, or Void
// expect-error: MS3000 10:23 extern parameter values has type List, which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them
// expect-error: MS3000 12:22 an extern cannot return a result: C has no Error to return; return the C value (CErrno[Handle] keeps errno) and build the Error in a Manuscript function that calls it
// expect-error: MS3000 14:25 extern parameter f has type fn(&Map[String, Int]) Int, which cannot cross the native boundary; a function an extern takes has at most 6 parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void
// expect-error: MS3000 16:26 extern parameter f has type fn() Handle, which cannot cross the native boundary; a function an extern takes has at most 6 parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void
