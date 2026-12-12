// The record a faulting program leaves in the file MS_FAULT_RECORD names (see
// src/runtime/core/record.h): what `ms run --json` reports as `fault`.
import (
	Bytes from "@std/bytes.ms",
	JsonValue from "@std/data/json.ms",

	FaultFrame, FaultPosition, FaultRecord, fault_value from "./report_json.ms",
	MS_EXIT_ABORT,
	MS_EXIT_NO_MEMORY,
	MS_EXIT_STACK_OVERFLOW,
	MS_EXIT_TEST_FAILURE,
	MS_FAULT_KIND_DEADLOCK,
	MS_FAULT_KIND_DIVISION_BY_ZERO,
	MS_FAULT_KIND_INCOMPLETE_CLEANUP,
	MS_FAULT_KIND_INDEX_OUT_OF_RANGE,
	MS_FAULT_KIND_OUT_OF_MEMORY,
	MS_FAULT_KIND_OVERFLOW,
	MS_FAULT_KIND_STACK_OVERFLOW,
	MS_FAULT_KIND_TEST_FAILURE from "@abi/abi.ms",
)

// A cursor over the record; `ok` goes false at the first short read.
type Reader {
	bytes Bytes
	at Int = 0
	ok Bool = true
}

fn var Reader.u8() Int {
	if not self.ok or self.at >= self.bytes.length().to_int_wrapping() {
		self.ok = false
		return 0
	}

	value := self.bytes.get(self.at.to_uint64_wrapping()).to_int()
	self.at += 1
	return value
}

fn var Reader.u32() Int {
	if not self.ok or self.bytes.length().to_int_wrapping() - self.at < 4 {
		self.ok = false
		return 0
	}

	value := self.bytes.uint32_le(self.at.to_uint64_wrapping()).get().to_int()
	self.at += 4
	return value
}

fn var Reader.text() String {
	size := self.u32()

	if not self.ok or self.bytes.length().to_int_wrapping() - self.at < size {
		self.ok = false
		return ""
	}

	piece := (
		self.bytes.view(
			self.at.to_uint64_wrapping(), (self.at + size).to_uint64_wrapping()
		).decode_utf8()
		or ""
	)
	self.at += size
	return piece.clone()
}

fn var Reader.frame() FaultFrame {
	file := self.text()
	line := self.u32()
	function := self.text()
	repeated := self.u32()
	return FaultFrame(function, file, line, if repeated > 0 { repeated } else { null })
}

fn kind_name(kind Int) String {
	if kind == MS_FAULT_KIND_INCOMPLETE_CLEANUP { return "incomplete_cleanup" }
	if kind == MS_FAULT_KIND_STACK_OVERFLOW { return "stack_overflow" }
	if kind == MS_FAULT_KIND_DEADLOCK { return "deadlock" }
	if kind == MS_FAULT_KIND_DIVISION_BY_ZERO { return "division_by_zero" }
	if kind == MS_FAULT_KIND_OVERFLOW { return "overflow" }
	if kind == MS_FAULT_KIND_INDEX_OUT_OF_RANGE { return "index_out_of_range" }
	if kind == MS_FAULT_KIND_TEST_FAILURE { return "test_failure" }
	if kind == MS_FAULT_KIND_OUT_OF_MEMORY { return "out_of_memory" }

	return "fault"
}

// The status a process ends with after a fault of `kind`.
fn exit_status(kind Int) Int {
	if kind == MS_FAULT_KIND_TEST_FAILURE { return MS_EXIT_TEST_FAILURE }
	if kind == MS_FAULT_KIND_STACK_OVERFLOW { return MS_EXIT_STACK_OVERFLOW }
	if kind == MS_FAULT_KIND_OUT_OF_MEMORY { return MS_EXIT_NO_MEMORY }

	return MS_EXIT_ABORT
}

// The fault the record `bytes` holds, or null for anything that is not a version 2
// record or is cut short.
export fn read_fault_record(bytes &Bytes) FaultRecord? {
	if bytes.length() < 5 or bytes.view(0, 4).decode_utf8() != "MSFR" { return null }

	var reader = Reader(bytes.clone())
	reader.at = 4
	if reader.u8() != 2 { return null }

	void reader.u32()

	kind := reader.u8()
	flags := reader.u8()
	message := reader.text()
	var trace = List[FaultFrame]()
	frames := reader.u32()

	for _step in 0..frames {
		if not reader.ok { break }

		trace.append(reader.frame())
	}

	started := reader.u32()

	for _step in 0..started {
		if not reader.ok { break }

		void reader.frame()
	}

	var notes = List[String]()
	note_count := reader.u32()

	for _step in 0..note_count {
		if not reader.ok { break }

		notes.append(reader.text())
	}

	if not reader.ok { return null }

	var position FaultPosition? = null
	if not trace.is_empty() {
		position = FaultPosition(trace[0].file.clone(), trace[0].line)
	}
	return FaultRecord(
		kind_name(kind), message.clone(), trace.clone(), flags % 2 == 1,
		kind != MS_FAULT_KIND_INCOMPLETE_CLEANUP, notes.clone(), exit_status(kind),
		position
	)
}

// The nested `fault` object of a run document for the record `bytes`, or null.
export fn read_fault_value(bytes &Bytes) JsonValue? {
	fault := read_fault_record(bytes)
	if fault == null { return null }

	return fault_value(fault)
}
