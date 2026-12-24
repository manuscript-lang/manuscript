// conform: tags=stdlib-json,tier-io
// conform: phase=run
import (
	print from "@std/core.ms",
	JsonOptions, parse from "@std/data/json.ms",
)

// ms: allow_effect std.console.write
fn default_label() String {
	print("evaluated")
	return "default"
}

type Item {
	label String = default_label()
}

type Payload {
	item Item
}

// ms: allow_effect std.console.write
fn invalid_inputs() Void {
	print(parse[Item]("{} trailing").err().kind or "")
	print(parse[Payload]("{\"item\":{}").err().kind or "")

	limits := JsonOptions(max_values: 2)
	print(parse[List[Item]]("[{},{}]", limits).err().kind or "")
	print(parse[List[Item]]("[{},1]").err().kind or "")
	print(parse[Payload]("{\"item\":{},\"item\":{}}").err().kind or "")

	strict := JsonOptions(ignore_unknown_fields: false)
	print(parse[Item]("{\"extra\":true}", strict).err().kind or "")
	print(parse[Map[String, Item]]("{\"0\":{},\"1\":false}").err().kind or "")
	print(parse[Map[String, Item]]("{\"0\":{},\"\\u0030\":{}}").err().kind or "")
}

fn main() Void! {
	invalid_inputs()
	print(parse[Item]("{\"label\":\"explicit\"}")?.label)
	print(parse[Item]("{} \t")?.label)

	// A later unknown field must not cause a second call to the nested default.
	print(parse[Payload]("{\"item\":{},\"extra\":true}")?.item.label)
	print(parse[List[Item]]("[{},{\"label\":\"explicit\"},{}]")?.length())
	print(parse[Map[String, Item]]("{\"0\":{},\"-0\":{}}")?.length())
}
// expect-exit: 0
// expect-stdout: EBADMSG
// expect-stdout: EBADMSG
// expect-stdout: EOVERFLOW
// expect-stdout: EBADMSG
// expect-stdout: EBADMSG
// expect-stdout: EBADMSG
// expect-stdout: EBADMSG
// expect-stdout: EBADMSG
// expect-stdout: explicit
// expect-stdout: evaluated
// expect-stdout: default
// expect-stdout: evaluated
// expect-stdout: default
// expect-stdout: evaluated
// expect-stdout: evaluated
// expect-stdout: 3
// expect-stdout: evaluated
// expect-stdout: evaluated
// expect-stdout: 2
