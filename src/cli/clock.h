/* cli/clock.h: the wall-clock time the commands measure their own run times and time limits with. */
#ifndef MS_CLI_CLOCK_H
#define MS_CLI_CLOCK_H

#include <stdint.h>

/* The wall-clock time in milliseconds. */
uint64_t clock_now_ms(void);

#endif
