/* Stack walking support: generated code keeps a frame pointer here, so the walk needs nothing native. */
#include "runtime/sys/sys.h"

bool ms_sys_frame_pointer_chain(void) { return true; }

void ms_sys_unwind(bool (*visit)(uintptr_t, void *), void *context, size_t max_frames) {
  (void)visit;
  (void)context;
  (void)max_frames;
}
