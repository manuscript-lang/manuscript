import (
	expect_equal from "@std/test/test.ms",

	BuildArtifact,
	BuildDocument,
	JsonDiag,
	RunDocument,
	render_build,
	render_run from "./report_json.ms",
	JsonPos from "@tooling/json_document.ms",
)

// What C `ms run --json` writes for a program that failed to compile (`reason` before
// `diagnostics`).
test "a run document writes reason before diagnostics, as C does" {
	diagnostic := JsonDiag(
		"MS3001",
		"type",
		"expected Int, found String (in the return value)",
		JsonPos("bad.ms", 2, 12, 24),
	)
	text := render_run(RunDocument(1, "/tmp", 1, "", "", [diagnostic], "compile_error"))
	expect_equal(text, """
	{
	  "format": 1,
	  "source_root": "/tmp",
	  "exit_code": 1,
	  "stdout": "",
	  "stderr": "",
	  "reason": "compile_error",
	  "diagnostics": [
	    {
	      "code": "MS3001",
	      "phase": "type",
	      "message": "expected Int, found String (in the return value)",
	      "position": {
	        "file": "bad.ms",
	        "line": 2,
	        "column": 12,
	        "offset": 24
	      }
	    }
	  ]
	}
	""")?
}

test "a run document without a reason leaves it out" {
	text := render_run(RunDocument(1, "/tmp", 0, "hi\n", "", [], null))
	expect_equal(
		text,
		"{\n  \"format\": 1,\n  \"source_root\": \"/tmp\",\n  \"exit_code\": 0,\n  \"stdout\": \"hi\\n\",\n  \"stderr\": \"\",\n  \"diagnostics\": []\n}",
	)?
}

test "a failed build document writes reason before artifacts, as C does" {
	text := render_build(
		BuildDocument(
			1,
			"build",
			"Debug",
			"/tmp",
			"/tmp/out",
			false,
			1,
			[BuildArtifact("executable", "/tmp/out", "absent")],
			"",
			[],
			"compile_error",
		)
	)
	expect_equal(
		text,
		"{\n  \"format\": 1,\n  \"command\": \"build\",\n  \"build_type\": \"Debug\",\n  \"source_root\": \"/tmp\",\n  \"output\": \"/tmp/out\",\n  \"completed\": false,\n  \"exit_code\": 1,\n  \"reason\": \"compile_error\",\n  \"artifacts\": [\n    {\n      \"kind\": \"executable\",\n      \"path\": \"/tmp/out\",\n      \"state\": \"absent\"\n    }\n  ],\n  \"stdout\": \"\",\n  \"diagnostics\": []\n}",
	)?
}
