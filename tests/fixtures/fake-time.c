// A test-only LD_PRELOAD shim: the wall clock of the process (and the children that inherit the
// environment) runs CC_FAKE_TIME_OFFSET_SECONDS ahead (negative: behind) of the real one.
// It lets an end-to-end test create browsing history that is days old through the browser's own
// history and sync code, without editing databases. Only CLOCK_REALTIME is shifted; monotonic
// clocks, timers and sleeps are untouched.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

static long offset_seconds(void) {
  static long value;
  static int loaded;
  if (!loaded) {
    const char* text = getenv("CC_FAKE_TIME_OFFSET_SECONDS");
    value = text ? strtol(text, 0, 10) : 0;
    loaded = 1;
  }
  return value;
}

int clock_gettime(clockid_t clock, struct timespec* out) {
  static int (*real)(clockid_t, struct timespec*);
  if (!real) real = (int (*)(clockid_t, struct timespec*))dlsym(RTLD_NEXT, "clock_gettime");
  int result = real(clock, out);
  if (result == 0 && (clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE)) out->tv_sec += offset_seconds();
  return result;
}

int gettimeofday(struct timeval* out, void* zone) {
  static int (*real)(struct timeval*, void*);
  if (!real) real = (int (*)(struct timeval*, void*))dlsym(RTLD_NEXT, "gettimeofday");
  int result = real(out, zone);
  if (result == 0 && out) out->tv_sec += offset_seconds();
  return result;
}

time_t time(time_t* out) {
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  if (out) *out = now.tv_sec;
  return now.tv_sec;
}
