#include <stddef.h>
#include <stdio.h>
#include <windows.h>

int main(void) {
  printf("FileTime size=%zu align=%zu low=%zu high=%zu\n", sizeof(FILETIME), _Alignof(FILETIME),
         offsetof(FILETIME, dwLowDateTime), offsetof(FILETIME, dwHighDateTime));
  return 0;
}
