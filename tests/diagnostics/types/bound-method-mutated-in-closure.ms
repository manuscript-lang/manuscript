// conform: tags=testing,tier-core
// conform: phase=check
// A method value borrows its receiver for the call. A closure argument that changes the
// receiver is rejected after any statement of its body, not only the first; clone the
// receiver first (`values.clone().any`) to iterate a snapshot.
export fn main() Int {
	var values Map[String, Int] = {"b": 2, "a": 1}
	var seen List[String] = []
	any_of := values.any

	found := any_of(
		(key, value) => {
			seen.append(key)
			values.remove("a")
			return value == 1
		}
	)

	if found { return 1 }

	return 0
}
// expect-error: MS3000 13:18 cannot move borrowed value `key` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
