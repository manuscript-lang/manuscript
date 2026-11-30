/* Standard streams on Windows: a closed stream has no handle, so nothing else can take its place. */
#include "runtime/sys/sys.h"

void ms_sys_standard_streams_open(void) {}
