// The memory every settings and show document is built in. When it runs out ArduinoJson drops
// what doesn't fit and carries on, so the text that comes out is valid JSON with parts missing:
// configToJson, sharedConfigJson and showToJson check for that and return "" instead, and nothing
// short is ever saved or sent to the cluster. Tests swap in an allocator that runs out.
#pragma once

#include <ArduinoJson.h>

#include <string>

namespace aether {

ArduinoJson::Allocator *jsonAllocator();
void setJsonAllocator(ArduinoJson::Allocator *a);  // nullptr = the usual one

// Writes `v` (a document or a part of one) out as text. False, with `out` empty, when there isn't
// one block of memory for it. serializeJson into a plain std::string grows it by doubling, and a
// growth that fails stops the node (there are no exceptions on this platform): a 12 KB show on a
// node whose free memory was in pieces restarted it in the middle of a show. So the size is
// measured first and the memory asked for where the answer can be "no".
template <typename T>
bool jsonTextOf(const T &v, std::string &out) {
  out.clear();
  const size_t n = measureJson(v);
  void *probe = jsonAllocator()->allocate(n + 1);
  if (!probe) return false;
  jsonAllocator()->deallocate(probe);
  out.reserve(n);
  serializeJson(v, out);
  return true;
}
// A whole document: "" if it ran out of memory while it was built (parts would be missing) or
// there is no room for its text
std::string jsonText(const JsonDocument &d);

}  // namespace aether
