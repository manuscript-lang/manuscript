// conform: tags=alternatives,diagnostics,formatter,match,records,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/testdata/projects/same_type_names/other.ms
export type Point {
	x Int
}

export enum Mode {
	Off
	On
}

export fn shifted() Int {
	return Point(10).x + 1
}

export fn flip() Int {
	return match Mode.Off {
		Mode.Off => 2
		_ => 0
	}
}
// expect-exit: 0
