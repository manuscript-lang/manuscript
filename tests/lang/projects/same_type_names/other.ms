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
