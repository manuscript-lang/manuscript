// conform: tags=diagnostics
// conform: phase=check
fn f() Int {
	a := SetBuilder[Int]()
	b := SetBuilder[Int]()
	m := Queue[Int]()
	n := Queue[Int]()
	return 0
}
// expect-error: MS2001 4:10 unknown binding SetBuilder; run 'ms search SetBuilder' to look up stdlib or project symbols
// expect-error: MS2001 5:10 unknown binding SetBuilder; run 'ms search SetBuilder' to look up stdlib or project symbols
// expect-error: MS2001 6:10 unknown binding Queue; import Queue from "@std/collections/queue.ms"
// expect-fix: 1:1-1:1 "import Queue from \"@std/collections/queue.ms\"\n"
// expect-error: MS2001 7:10 unknown binding Queue; import Queue from "@std/collections/queue.ms"
// expect-fix: 1:1-1:1 "import Queue from \"@std/collections/queue.ms\"\n"
