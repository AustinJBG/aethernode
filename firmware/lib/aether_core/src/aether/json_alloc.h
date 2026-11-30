// The memory every settings and show document is built in. When it runs out ArduinoJson drops
// what doesn't fit and carries on, so the text that comes out is valid JSON with parts missing:
// configToJson, sharedConfigJson and showToJson check for that and return "" instead, and nothing
// short is ever saved or sent to the cluster. Tests swap in an allocator that runs out.
#pragma once

#include <ArduinoJson.h>

namespace aether {

ArduinoJson::Allocator *jsonAllocator();
void setJsonAllocator(ArduinoJson::Allocator *a);  // nullptr = the usual one

}  // namespace aether
