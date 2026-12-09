// expect-debug: string_clones=0 string_clone_bytes=0
// expect-release: string_clones=0 string_clone_bytes=0
// A record built from a string literal takes the literal's own two words: the bytes
// live forever, so nothing is copied, however long the literal.
type Event {
	id Int
	name String
}

export fn main() Int {
	var events List[Event] = []
	for i in 0..1000 {
		events.append(Event(i, "an-event-name-over-sixteen-bytes"))
	}
	return (events.length() - 1000).to_int() or 1
}
