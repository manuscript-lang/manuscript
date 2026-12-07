// The tree a callable's flow is recorded in (src/tooling/views.c).

// One step and what hangs under it.
export type ViewNode {
	label, kind, reference, file String = ""
	line, omitted Int = 0
	kids List[ViewNode] = []
}

// One project file and the paths it imports, sorted.
export type ModuleImports {
	file String
	paths List[String]
}
