#include <stddef.h>
#include <stdio.h>
#include <time.h>

int main(void) {
  printf("Timespec size=%zu align=%zu sec=%zu nsec=%zu\n", sizeof(struct timespec), _Alignof(struct timespec),
         offsetof(struct timespec, tv_sec), offsetof(struct timespec, tv_nsec));
  return 0;
}
