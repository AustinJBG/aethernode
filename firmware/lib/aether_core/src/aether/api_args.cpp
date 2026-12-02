#include "api_args.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace aether {
namespace api_args {

namespace {
bool sameWord(const char *a, const char *b) {
  for (; *a && *b; a++, b++)
    if (std::tolower(static_cast<unsigned char>(*a)) != *b) return false;
  return !*a && !*b;
}
}  // namespace

bool number(const char *text, double &out) {
  if (!text) return false;
  while (*text == ' ') text++;
  static const char *const kOne[] = {"true", "on", "yes"}, *const kZero[] = {"false", "off", "no"};
  for (const char *w : kOne)
    if (sameWord(text, w)) return out = 1, true;
  for (const char *w : kZero)
    if (sameWord(text, w)) return out = 0, true;
  if (!*text) return false;
  char *end = nullptr;
  const double v = std::strtod(text, &end);
  if (end == text) return false;
  while (*end == ' ') end++;
  if (*end || !std::isfinite(v)) return false;
  out = v;
  return true;
}

}  // namespace api_args
}  // namespace aether
