// `groups[k].append(x)` and `groups[k].length()` read the entry where the map holds it: no copy of the list.
fn main() Void {
	var groups Map[Int, List[Int]] = {}
	groups[1] = []
	groups[1].append(5)
	print(groups[1].length())
}
