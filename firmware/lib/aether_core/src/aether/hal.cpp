#include "hal.h"

#include <cstdarg>
#include <cstdio>

namespace aether {

void LogSink::printf(const char *fmt, ...) {
  char buf[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  write(buf);
}

}  // namespace aether
