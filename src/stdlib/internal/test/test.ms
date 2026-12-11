import msrt_test_capture_read from "@std/internal/abi/test.ms"

export fn test_capture_take(id Int) String {
	return msrt_test_capture_read(id, false)
}

export fn test_capture_fault(id Int) String {
	return msrt_test_capture_read(id, true)
}
