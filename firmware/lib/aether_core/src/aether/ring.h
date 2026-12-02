// A fixed-size double-ended queue: no heap after construction. Pure C++.
//
// The send queues used std::deque, which takes a 512-byte block from the heap as its cursor
// moves on (one new/delete every 512 light sends or 21 raw packets). On a heap whose largest block
// has been seen at 2.3 KB, a failed one aborts the node mid-show (O-09). A light is queued at most
// once, so 256 places always hold the light queue; the raw queue is capped anyway.
#pragma once

#include <cstddef>

namespace aether {

template <typename T, size_t N>
class Ring {
 public:
  size_t size() const { return n_; }
  bool empty() const { return n_ == 0; }
  bool full() const { return n_ == N; }
  static constexpr size_t capacity() { return N; }
  void clear() { head_ = n_ = 0; }

  // False (and nothing changes) when full
  bool push_back(const T &v) {
    if (n_ == N) return false;
    buf_[wrap(head_ + n_)] = v;
    n_++;
    return true;
  }
  bool push_front(const T &v) {
    if (n_ == N) return false;
    head_ = wrap(head_ + N - 1);
    buf_[head_] = v;
    n_++;
    return true;
  }
  // Only when not empty
  T &front() { return buf_[head_]; }
  const T &front() const { return buf_[head_]; }
  void pop_front() {
    if (!n_) return;
    head_ = wrap(head_ + 1);
    n_--;
  }
  // i-th from the front
  T &operator[](size_t i) { return buf_[wrap(head_ + i)]; }
  const T &operator[](size_t i) const { return buf_[wrap(head_ + i)]; }
  // Removes the i-th from the front, keeping the order of the rest
  void eraseAt(size_t i) {
    if (i >= n_) return;
    for (size_t k = i; k + 1 < n_; k++) (*this)[k] = (*this)[k + 1];
    n_--;
  }

  class const_iterator {
   public:
    const_iterator(const Ring *r, size_t i) : r_(r), i_(i) {}
    const T &operator*() const { return (*r_)[i_]; }
    const_iterator &operator++() {
      i_++;
      return *this;
    }
    bool operator!=(const const_iterator &o) const { return i_ != o.i_; }

   private:
    const Ring *r_;
    size_t i_;
  };
  const_iterator begin() const { return const_iterator(this, 0); }
  const_iterator end() const { return const_iterator(this, n_); }

 private:
  static size_t wrap(size_t i) { return i % N; }
  T buf_[N] = {};
  size_t head_ = 0, n_ = 0;
};

}  // namespace aether
