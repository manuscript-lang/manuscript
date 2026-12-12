/* The same recurrence in C: 16 candidates one pair at a time, as `scalar` in main.ms. clang -O3 */
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define WIDTH 16
#define LEN 64

static uint64_t scalar(const int16_t *query, const int16_t *cand, uint64_t k) {
  uint64_t row[LEN + 1];
  for (uint64_t j = 0; j <= LEN; j++) row[j] = j;
  for (uint64_t i = 0; i < LEN; i++) {
    uint64_t diag = row[0];
    row[0] = i + 1;
    for (uint64_t j = 0; j < LEN; j++) {
      uint64_t sub = diag + (query[i] == cand[j * WIDTH + k] ? 0 : 1), up = row[j + 1] + 1, left = row[j] + 1;
      diag = row[j + 1];
      uint64_t best = sub < up ? sub : up;
      row[j + 1] = best < left ? best : left;
    }
  }
  return row[LEN];
}

int main(void) {
  int16_t query[LEN], cand[LEN * WIDTH];
  for (uint64_t j = 0; j < LEN; j++) {
    query[j] = (int16_t)((j * 7 + 3) % 26);
    for (uint64_t k = 0; k < WIDTH; k++) cand[j * WIDTH + k] = (int16_t)(((j + k) * 5 + k * 3) % 26);
  }
  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  uint64_t sum = 0;
  for (int r = 0; r < 2000; r++)
    for (uint64_t k = 0; k < WIDTH; k++) sum += scalar(query, cand, k);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  printf("checksum %llu\nscalar us %lld\n", (unsigned long long)sum, ((long long)(t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec)) / 1000);
  return 0;
}
