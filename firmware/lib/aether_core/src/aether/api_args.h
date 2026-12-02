// Reading the values a request gives (?on=true, {"value":0.5}). Pure C++, so it's tested natively.
#pragma once

namespace aether {
namespace api_args {

// A number as text: "0.5", "1", and the words true/false/on/off/yes/no (1 or 0). false when it's
// empty, not a number, has anything after the number, or isn't finite ("nan", "inf"). (The
// server's own reading made "true" 0, so ?on=true turned Blackout OFF, and "abc" 0.)
bool number(const char *text, double &out);

}  // namespace api_args
}  // namespace aether
