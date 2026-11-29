// conform: tags=collections,tier-core
// conform: phase=check
// An empty `[]` or `{}` is a list or a map whatever the annotation says; an empty Set is `Set[T]()`.
fn main() Void {
	var names Set[String] = []
	var seen Set[Int] = {}
	count Int := []
	print(names.length() + seen.length() + count)
}
// expect-error: MS3001 5:29 expected Set[String], found List[Never] (in the initializer of 'names')
// expect-error: MS3001 6:25 expected Set[Int], found Map[Never, Never] (in the initializer of 'seen')
// expect-error: MS3001 7:18 expected Int, found List[Never] (in the initializer of 'count')
