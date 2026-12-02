#include "json_alloc.h"

namespace aether {

namespace {
ArduinoJson::Allocator *g_alloc = nullptr;
}

ArduinoJson::Allocator *jsonAllocator() { return g_alloc ? g_alloc : ArduinoJson::detail::DefaultAllocator::instance(); }

void setJsonAllocator(ArduinoJson::Allocator *a) { g_alloc = a; }

std::string jsonText(const JsonDocument &d) {
  std::string out;
  if (d.overflowed() || !jsonTextOf(d, out)) return "";
  return out;
}

}  // namespace aether
