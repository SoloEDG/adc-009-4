#include "queue.hpp"
#include <cassert>
#include <iostream>
#include <thread>
#include <vector>
int main() {
 for(size_t capacity : {1,2,64}) {
  WorkDeque q(capacity); uint64_t x;
  assert(!q.pop(x)); assert(!q.steal(x));
  for(size_t i=0;i<capacity;++i) assert(q.push(i));
  assert(!q.push(999));
  for(size_t i=capacity;i>0;--i){assert(q.pop(x));assert(x==i-1);}
  for(size_t i=0;i<capacity;++i) assert(q.push(i));
  for(size_t i=0;i<capacity;++i){assert(q.steal(x));assert(x==i);}
  for(int round=0;round<1000;++round) {
   assert(q.push(round)); std::atomic<int> wins{0};
   std::vector<std::thread> ts;
   for(int t=0;t<4;++t) ts.emplace_back([&]{uint64_t v;if(q.steal(v)){assert(v==uint64_t(round));++wins;}});
   if(q.pop(x)){assert(x==uint64_t(round));++wins;}
   for(auto& t:ts)t.join();
   assert(wins==1);
  }
 }
 std::cout << "empty/full/wraparound/single-task owner vs 4 thieves: PASS\n";
 // Owner-side growth preserves LIFO/FIFO ends and never shrinks.
 {
  WorkDeque q(2);uint64_t x;
  assert(q.push(1)&&q.push(2));
  assert(!q.push(3));
  assert(q.grow(8)&&q.capacity()==8);
  assert(q.push(3));
  assert(q.steal(x)&&x==1);
  assert(q.pop(x)&&x==3);
  assert(q.pop(x)&&x==2);
  assert(!q.pop(x)&&!q.steal(x));
  assert(!q.grow(8)&&!q.grow(4));
  assert(q.grow(16)&&q.capacity()==16);
  assert(q.push(9)&&q.pop(x)&&x==9);
 }
 // Growth while thieves are actively stealing: every published value is
 // consumed exactly once, and no thief can observe reclaimed storage because
 // retired rings outlive the concurrent section.
 {
  const uint64_t n=200000;
  WorkDeque q(2);
  std::atomic<bool> done{false};
  std::vector<std::vector<uint64_t>> got(5);
  std::vector<std::thread> ts;
  for(int t=0;t<4;++t)ts.emplace_back([&,t]{uint64_t v;while(!done.load()){if(q.steal(v))got[size_t(t)+1].push_back(v);else std::this_thread::yield();}});
  uint64_t i=0;
  while(i<n){
   if(q.push(i)){++i;continue;}
   if(q.capacity()<n)q.grow(q.capacity()*2);
   uint64_t v;if(q.pop(v))got[0].push_back(v);
  }
  uint64_t v;while(q.pop(v))got[0].push_back(v);
  done=true;for(auto& t:ts)t.join();
  std::vector<unsigned char> seen(n);uint64_t total=0;
  for(auto& g:got)for(auto value:g){assert(value<n);assert(!seen[size_t(value)]++);++total;}
  assert(total==n);
  std::cout<<"grow during concurrent steals, exact-once "<<n<<" items: PASS\n";
 }
}
