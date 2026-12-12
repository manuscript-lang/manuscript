// ms: allow_effect std.fs.write

// macOS TBD v4 SDK stub generator (mirrors src/compiler/link/sdk_stubs.c).
import (
	create_directory, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",

	MachoSymbols from "./macho.ms",
)

fn library_index(name &String) Int {
	if name.starts_with("_Sec") or name.starts_with("_kSec") { return 1 }
	if name.starts_with("_CF") or name.starts_with("_kCF") { return 2 }
	if name.starts_with("_SC") or name.starts_with("_kSC") { return 3 }

	return 0
}

fn append_unique(
	var list &List[String], var seen &Map[String, Bool], name &String
) Void {
	if seen.get(name) != null { return }

	seen[name.clone()] = true
	list.append(name.clone())
}

export fn format_tbd_stub(arch, install_name &String, symbols &List[String]) String {
	var parts = List[String]()
	parts.append(
		f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ {arch}-macos ]\ninstall-name: '{install_name}'\ncurrent-version: 1\nexports:\n  - targets: [ {arch}-macos ]\n    symbols: ["
	)

	var index = 0

	for sym in symbols {
		if index == 0 {
			parts.append("\n")
		} else {
			parts.append(",\n")
		}

		parts.append(f"      '{sym}'")
		index += 1
	}

	parts.append(" ]\n...\n")
	return parts.join("")
}

fn write_one_stub(
	sdk_dir, rel_file, arch, install_name &String, symbols &List[String]
) Void! {
	path := lexical_path(sdk_dir.clone()).join([rel_file.clone()]).text
	text := format_tbd_stub(arch, install_name, symbols)
	write_file(path, text, replace: true).wait()?
}

// Writes TBD v4 stubs for libSystem, Security, CoreFoundation, and SystemConfiguration
// under `sdk_dir` for all undefined symbols not defined by the linked inputs.
export fn write_sdk_stubs(sdk_dir, arch &String, symbols &MachoSymbols) Void! {
	var defined = Map[String, Bool]()
	for name in symbols.defined {
		defined[name.clone()] = true
	}

	var sys_syms = List[String]()
	var sec_syms = List[String]()
	var cf_syms = List[String]()
	var sc_syms = List[String]()
	var seen = Map[String, Bool]()

	for name in symbols.undefined {
		if defined.get(name) != null { continue }

		idx := library_index(name)

		if idx == 1 {
			append_unique(sec_syms, seen, name)
		} else if idx == 2 {
			append_unique(cf_syms, seen, name)
		} else if idx == 3 {
			append_unique(sc_syms, seen, name)
		} else {
			append_unique(sys_syms, seen, name)
		}
	}

	append_unique(sys_syms, seen, "dyld_stub_binder")

	dirs := [
		"usr/lib", "System/Library/Frameworks/Security.framework",
		"System/Library/Frameworks/CoreFoundation.framework",
		"System/Library/Frameworks/SystemConfiguration.framework"
	]
	for rel in dirs {
		create_directory(
			lexical_path(sdk_dir.clone()).join([rel.clone()]).text, recursive: true
		)?
	}
	write_one_stub(
		sdk_dir, "usr/lib/libSystem.tbd", arch, "/usr/lib/libSystem.B.dylib", sys_syms
	)?
	write_one_stub(
		sdk_dir, "System/Library/Frameworks/Security.framework/Security.tbd", arch,
		"/System/Library/Frameworks/Security.framework/Versions/A/Security", sec_syms
	)?
	write_one_stub(
		sdk_dir,
		"System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd",
		arch,
		"/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
		cf_syms,
	)?
	write_one_stub(
		sdk_dir,
		"System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration.tbd",
		arch,
		"/System/Library/Frameworks/SystemConfiguration.framework/Versions/A/SystemConfiguration",
		sc_syms,
	)?
}
