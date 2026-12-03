// Per-light state, indexed by light ID (0-255) like an array of 256, but holding an entry only for
// the lights that have been used. The tables it replaces were 256 entries each whatever the rig:
// about 45 KB of memory on a node with two lights, on a chip with under 40 KB free. Pure C++.
//
//   ByLight<Slot> slots_;
//   slots_[id].pending = true;         // makes the entry on first use
//   if (constSlots[id].pending) ...    // const access never makes one: an unused light reads as the default
//   for (Slot &s : slots_) ...         // only the lights that have an entry
//
// A reference to an entry stays valid as others are added (each entry is its own allocation, made
// once and kept: lights are few and are first used at start-up, so nothing churns).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace aether {

template <typename T>
class ByLight {
 public:
  ByLight() { memset(index_, kNone, sizeof(index_)); }
  // Every light reads as `init` until it's written
  explicit ByLight(const T &init) : init_(init), spill_(init) { memset(index_, kNone, sizeof(index_)); }
  ByLight(const ByLight &o) { *this = o; }
  ByLight &operator=(const ByLight &o) {
    if (this == &o) return *this;
    init_ = o.init_;
    spill_ = o.spill_;
    memcpy(index_, o.index_, sizeof(index_));
    items_.clear();
    for (const std::unique_ptr<T> &p : o.items_) items_.emplace_back(new T(*p));
    return *this;
  }

  T &operator[](size_t id) {
    uint8_t &ix = index_[id & 0xFF];
    if (ix == kNone) {
      if (items_.size() >= kNone) return spill_;  // all 255 slots taken (IDs are 1-255): can't happen with real lights
      items_.emplace_back(new T(init_));
      ix = static_cast<uint8_t>(items_.size() - 1);
    }
    return *items_[ix];
  }
  const T &operator[](size_t id) const {
    const uint8_t ix = index_[id & 0xFF];
    return ix == kNone ? init_ : *items_[ix];
  }
  // The light's entry, or nullptr if it has none yet (never makes one)
  T *find(size_t id) {
    const uint8_t ix = index_[id & 0xFF];
    return ix == kNone ? nullptr : items_[ix].get();
  }
  const T *find(size_t id) const {
    const uint8_t ix = index_[id & 0xFF];
    return ix == kNone ? nullptr : items_[ix].get();
  }
  // How many lights have an entry
  size_t count() const { return items_.size(); }

  template <typename It, typename R>
  struct Iter {
    It it;
    R &operator*() const { return **it; }
    Iter &operator++() {
      ++it;
      return *this;
    }
    bool operator!=(const Iter &o) const { return it != o.it; }
  };
  using Store = std::vector<std::unique_ptr<T>>;
  Iter<typename Store::iterator, T> begin() { return {items_.begin()}; }
  Iter<typename Store::iterator, T> end() { return {items_.end()}; }
  Iter<typename Store::const_iterator, const T> begin() const { return {items_.begin()}; }
  Iter<typename Store::const_iterator, const T> end() const { return {items_.end()}; }

 private:
  static constexpr uint8_t kNone = 0xFF;
  uint8_t index_[256];  // light ID -> place in items_, kNone = no entry
  Store items_;
  T init_{};
  T spill_{};
};

// One yes/no per light ID (0-255) in 32 bytes, where a bool[256] took 256 (0.31.0: five of those
// tables were 1.1 KB of the node's memory). Reads and writes like the array it replaces:
//   bits[id] = true;  if (bits[id]) ...;  bits.clear();
class LightBits {
 public:
  class Ref {
   public:
    Ref(uint32_t &w, uint32_t m) : w_(w), m_(m) {}
    operator bool() const { return (w_ & m_) != 0; }
    Ref &operator=(bool on) {
      if (on) w_ |= m_;
      else w_ &= ~m_;
      return *this;
    }

   private:
    uint32_t &w_;
    uint32_t m_;
  };
  bool operator[](size_t id) const { return (w_[(id & 0xFF) >> 5] >> (id & 31)) & 1u; }
  Ref operator[](size_t id) { return Ref(w_[(id & 0xFF) >> 5], 1u << (id & 31)); }
  void clear() { memset(w_, 0, sizeof(w_)); }

 private:
  uint32_t w_[8] = {0};
};

}  // namespace aether
