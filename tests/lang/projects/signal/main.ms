import (
	Closeable from "@std/core.ms",
	WriteStream, stdout from "@std/io/io.ms",
)

type Resource {
	label String
	output WriteStream[String]
}

fn move Resource.close() Void! {
	void self.output.write(f"close {self.label}\n")
}

fn main() Void {
	var output = stdout()
	var _resource = Resource("parent", stdout())
	_child := Resource("child", stdout())
	void output.write("ready\n")
	while true {
		continue
	}
	void _resource.close()
}
