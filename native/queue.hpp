#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <deque>
#include <vector>
#include <stdexcept>
// Bounded Chase-Lev deque: exactly one owner calls push/pop/grow; any number of
// thieves call steal. Conservative seq_cst baseline, no dynamic reclamation of
// live rings: owner-initiated growth copies the live index range into a larger
// ring and every retired ring stays allocated until the deque itself is
// destroyed, so a thief delayed across a growth never dereferences freed
// storage. This is deferred reclamation at destruction, NOT hazard pointers or
// epoch-based reclamation, and it must not be described as either.
// steal() loads the ring pointer AFTER the top/bottom indices (canonical
// order): a thief that reads a retired ring observes values frozen at retire
// time; if the claimed index is no longer live its CAS on top fails and the
// stale value is discarded. A thief that reads the current ring sees the copy
// completed before the pointer swap. Atomic slots avoid a C++ data race when
// an unsuccessful thief is delayed across slot reuse. Signed monotonic indices
// must not exceed INT64_MAX-1.
class WorkDeque {
 struct Ring {
  const int64_t capacity;
  // C++20 value-initializes the atomics; a slot is never read before its first
  // write except transiently across growth, where the losing CAS discards it.
  std::unique_ptr<std::atomic<uint64_t>[]> slots;
  explicit Ring(size_t n):capacity(n),slots(new std::atomic<uint64_t>[n]()){}
 };
 std::vector<std::unique_ptr<Ring>> rings; // owner only; every ring, current and retired
 std::atomic<Ring*> current;
 alignas(64) std::atomic<int64_t> top{0};
 alignas(64) std::atomic<int64_t> bottom{0};
public:
 explicit WorkDeque(size_t n):current(nullptr){
  if(!n)throw std::invalid_argument("capacity");
  rings.push_back(std::make_unique<Ring>(n));
  current.store(rings.back().get());
 }
 bool push(uint64_t v){auto r=current.load();auto b=bottom.load();if(b-top.load()>=r->capacity)return false;r->slots[b%r->capacity].store(v);bottom.store(b+1);return true;}
 bool pop(uint64_t& v){auto r=current.load();auto b=bottom.load()-1;bottom.store(b);auto t=top.load();if(t<=b){v=r->slots[b%r->capacity].load();if(t==b){bool won=top.compare_exchange_strong(t,t+1);bottom.store(b+1);return won;}return true;}bottom.store(b+1);return false;}
 bool steal(uint64_t& v){auto t=top.load();auto b=bottom.load();auto r=current.load();if(t>=b)return false;v=r->slots[t%r->capacity].load();return top.compare_exchange_strong(t,t+1);}
 // Owner only. Copies the live range into a larger ring; the old ring is
 // retired, never written again, and freed only when this deque is destroyed.
 bool grow(size_t n){
  Ring* old=current.load();
  if(n<=size_t(old->capacity))return false;
  rings.push_back(std::make_unique<Ring>(n));
  Ring* fresh=rings.back().get();
  auto t=top.load(),b=bottom.load();
  for(auto i=t;i<b;++i)fresh->slots[i%n].store(old->slots[i%old->capacity].load());
  current.store(fresh);
  return true;
 }
 size_t capacity()const{return size_t(current.load()->capacity);}
 static bool lockFree(){return std::atomic<int64_t>{}.is_lock_free()&&std::atomic<uint64_t>{}.is_lock_free();}
};
class LockedDeque {
 size_t capacity; std::deque<uint64_t> items;std::mutex mutex;
public:
 explicit LockedDeque(size_t n):capacity(n){}
 bool push(uint64_t v){std::lock_guard lock(mutex);if(items.size()==capacity)return false;items.push_back(v);return true;}
 bool pop(uint64_t& v){std::lock_guard lock(mutex);if(items.empty())return false;v=items.back();items.pop_back();return true;}
 bool steal(uint64_t& v){std::lock_guard lock(mutex);if(items.empty())return false;v=items.front();items.pop_front();return true;}
};
// Single-thread correctness/performance reference without synchronization.
class SerialDeque {
 size_t capacity;std::deque<uint64_t> items;
public:
 explicit SerialDeque(size_t n):capacity(n){}
 bool push(uint64_t v){if(items.size()==capacity)return false;items.push_back(v);return true;}
 bool pop(uint64_t& v){if(items.empty())return false;v=items.back();items.pop_back();return true;}
 bool steal(uint64_t& v){if(items.empty())return false;v=items.front();items.pop_front();return true;}
};
