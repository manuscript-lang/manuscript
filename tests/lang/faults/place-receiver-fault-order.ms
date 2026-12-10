// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	expect_equal, expect_fault from "@std/test/test.ms",
)

type Cell {
	value UInt
}

fn var Cell.bump() Void {
	self.value += 1
}

// Faults with its own message, so a test tells which fault came first.
fn later() UInt {
	empty List[UInt] := []
	return empty[3]
}

fn bump_int(var x &UInt) Void {
	x += 1
}

fn index(var calls &UInt) UInt {
	calls += 1
	return 0
}

fn argument_place() Void {
	var grid List[List[UInt]] = []
	bump_int(grid[0][later()])
}

fn assigned_place() Void {
	var grid List[List[UInt]] = []
	grid[0][later()] = 1
}

fn map_place() Void {
	var table Map[String, List[UInt]] = Map()
	table["row"][later()] = 1
}

fn field_place() Void {
	var grid List[List[Cell]] = []
	grid[0][later()].value = 1
}

test "the receiver of a nested var argument faults before a later index runs" {
	message := expect_fault(argument_place)?
	expect_equal(message.contains("index 0 out of range"), true)?
	expect_equal(message.contains("index 3"), false)?
}

test "the receiver of a nested assignment faults before a later index runs" {
	message := expect_fault(assigned_place)?
	expect_equal(message.contains("index 0 out of range"), true)?
	expect_equal(message.contains("index 3"), false)?
}

test "a missing map key faults before a later index runs" {
	message := expect_fault(map_place)?
	expect_equal(message.contains("index 3"), false)?
}

test "the receiver of a nested field assignment faults before a later index runs" {
	message := expect_fault(field_place)?
	expect_equal(message.contains("index 0 out of range"), true)?
	expect_equal(message.contains("index 3"), false)?
}

test "a changing source receiver selects its element once" {
	var calls UInt = 0
	var cells = [Cell(1)]
	cells[index(calls)].bump()
	expect_equal(calls, 1)?
	expect_equal(cells[0].value, 2)?
}

type Door {
	id UInt
}

fn move Door.close() Void! {
	return ok()
}

fn at(var events &List[UInt]) UInt {
	events.append(1)
	return 0
}

fn resource_argument(var events &List[UInt]) Door {
	events.append(2)
	return Door(9)
}

test "a resource mutator selects its receiver once, before its arguments" {
	var events List[UInt] = []
	var rows List[List[Door]] = [[Door(0)]]
	rows[at(events)].set(0, resource_argument(events))
	expect_equal(rows[0][0].id, 9)?
	expect_equal(events, [1, 2])?
}

test "a map entry mutator selects its receiver once, before its arguments" {
	var events List[UInt] = []
	var table Map[String, List[UInt]] = Map()
	table.add("k", [1])
	table["k"].set(at(events), resource_argument(events).id)
	expect_equal(table["k"], [9])?
	expect_equal(events, [1, 2])?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
