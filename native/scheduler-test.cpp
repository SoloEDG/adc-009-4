#include "scheduler.hpp"
#include <cassert>
#include <chrono>
#include <iostream>
#include <thread>

using namespace std::chrono_literals;
void submitEventually(TaskScheduler& scheduler,int id){
 auto deadline=std::chrono::steady_clock::now()+10s;
 for(;;){
  auto result=scheduler.submit(id);
  if(result==SubmitResult::accepted)return;
  assert(result==SubmitResult::backpressure||result==SubmitResult::dependencyPending);
  assert(std::chrono::steady_clock::now()<deadline);
  std::this_thread::yield();
 }
}
void checkValues(const std::vector<TaskSpec>& specs,const std::vector<TaskResult>& actual){
 assert(specs.size()==actual.size());std::vector<uint64_t> reference(specs.size());
 for(size_t i=0;i<specs.size();++i){
  if(actual[i].state!=TaskState::completed)continue;
  uint64_t input=i;
  for(auto parent:specs[i].parents){assert(actual[parent].state==TaskState::completed);input^=reference[parent];}
  reference[i]=taskPayload(input,specs[i].work);
  assert(actual[i].value==reference[i]);
 }
}
int main(){
 {
  std::vector<TaskSpec> graph={{{},8},{{},8},{{0,1},8},{{2},8}};
  TaskScheduler s(graph,4,4);
  assert(s.submit(2)==SubmitResult::dependencyPending);
  assert(s.submit(0)==SubmitResult::accepted);
  assert(s.submit(1)==SubmitResult::accepted);
  assert(s.submit(2)==SubmitResult::accepted);
  assert(s.submit(3)==SubmitResult::accepted);
  s.start();s.close();s.join();auto result=s.results();
  for(auto& task:result)assert(task.state==TaskState::completed);
  checkValues(graph,result);
 }
 {
  std::vector<TaskSpec> graph={{{},0},{{},0},{{0,1},0}};
  TaskScheduler s(graph,2,3);
  assert(s.submit(0)==SubmitResult::accepted);
  assert(s.submit(1)==SubmitResult::accepted);
  assert(s.submit(2)==SubmitResult::accepted);
  s.cancel(0);s.start();s.close();s.join();auto r=s.results();
  assert(r[0].state==TaskState::cancelled);
  assert(r[1].state==TaskState::completed);
  assert(r[2].state==TaskState::cancelled);
  checkValues(graph,r);
 }
 {
  std::vector<TaskSpec> graph={{{},0},{{},0}};
  TaskScheduler s(graph,2,1);
  assert(s.submit(0)==SubmitResult::accepted);
  assert(s.submit(1)==SubmitResult::backpressure);
  s.start();s.close();s.join();auto r=s.results();
  assert(r[0].state==TaskState::completed&&r[1].state==TaskState::rejected);
  assert(s.submit(1)==SubmitResult::closed);
 }
 {
  TaskScheduler s({},4,8);s.start();s.close();s.join();assert(s.results().empty());
 }
 {
  std::vector<TaskSpec> graph={{{},5000000},{{0},1}};
  TaskScheduler s(graph,2,2);assert(s.submit(0)==SubmitResult::accepted);
  assert(s.submit(1)==SubmitResult::accepted);s.start();
  auto deadline=std::chrono::steady_clock::now()+5s;
  while(s.results()[0].state!=TaskState::running){assert(std::chrono::steady_clock::now()<deadline);std::this_thread::yield();}
  s.cancel(0);s.close();s.join();auto r=s.results();
  assert(r[0].state==TaskState::completed&&r[1].state==TaskState::cancelled);
  checkValues(graph,r);
 }
 for(int shape=0;shape<2;++shape){
  constexpr int n=10000;
  std::vector<TaskSpec> graph(n);
  for(int i=0;i<n;++i){graph[i].work=7;if(shape&&i)graph[i].parents.push_back((i-1)/2);}
  TaskScheduler s(graph,4,128);s.start();std::vector<std::thread> producers;
  for(int p=0;p<4;++p)producers.emplace_back([&,p]{for(int id=p;id<n;id+=4)submitEventually(s,id);});
  for(auto& t:producers)t.join();
  s.close();s.join();auto result=s.results();
  for(auto& task:result)assert(task.state==TaskState::completed);
  checkValues(graph,result);
  std::cout<<"shape="<<(shape?"tree":"independent")<<" tasks="<<n<<" workers=4 capacity=128 steals="<<s.stealCount()<<" PASS\n";
 }
 // Expansion admits a waiting burst; stats() exposes the admission boundary.
 {
  std::vector<TaskSpec> graph={{{},4},{{},4},{{},4},{{},4},{{},4},{{},4}};
  TaskScheduler s(graph,2,2);
  assert(s.submit(0)==SubmitResult::accepted);
  assert(s.submit(1)==SubmitResult::accepted);
  assert(s.submit(2)==SubmitResult::backpressure); // not admitted
  auto snap=s.stats();
  assert(snap.capacity==2&&snap.inFlight==2&&!snap.closed&&snap.expansions==0);
  assert(s.expand(6));
  snap=s.stats();assert(snap.capacity==6&&snap.inFlight==2&&snap.expansions==1);
  assert(s.submit(2)==SubmitResult::accepted);
  assert(s.submit(3)==SubmitResult::accepted);
  assert(s.submit(4)==SubmitResult::accepted);
  assert(s.submit(5)==SubmitResult::accepted);
  assert(s.submit(2)==SubmitResult::terminal); // already admitted earlier
  snap=s.stats();assert(snap.inFlight==6);
  s.start();s.close();s.join();
  snap=s.stats();assert(snap.inFlight==0&&snap.closed);
  auto r=s.results();
  for(auto& task:r)assert(task.state==TaskState::completed);
  checkValues(graph,r);
 }
 // Expansion is monotonic and bounded; invalid targets throw.
 {
  TaskScheduler s({{{},0}},1,4);
  assert(!s.expand(4)&&!s.expand(2));
  assert(s.expand(8));
  assert(!s.expand(8));
  bool threw=false;try{s.expand(0);}catch(const std::invalid_argument&){threw=true;}assert(threw);
  threw=false;try{s.expand(1000001);}catch(const std::invalid_argument&){threw=true;}assert(threw);
  s.close();
  assert(!s.expand(16)); // closed: expansion rejected, nothing changes
  assert(s.stats().capacity==8);
  s.start();s.join();
 }
 // Admitted tasks are not lost when expansion meets shutdown.
 {
  std::vector<TaskSpec> graph={{{},0},{{},0},{{},0},{{},0}};
  TaskScheduler s(graph,2,2);
  assert(s.submit(0)==SubmitResult::accepted);
  assert(s.submit(1)==SubmitResult::accepted);
  s.close();
  assert(!s.expand(8));
  s.start();s.join();
  auto r=s.results();
  assert(r[0].state==TaskState::completed&&r[1].state==TaskState::completed);
  assert(r[2].state==TaskState::rejected&&r[3].state==TaskState::rejected);
 }
 // Expansion during active claiming/completion: admitted burst keeps moving.
 {
  constexpr int n=10000;
  std::vector<TaskSpec> graph(n);
  for(int i=0;i<n;++i)graph[i].work=7;
  TaskScheduler s(graph,4,8);s.start();
  std::thread expander([&]{for(size_t cap=16;cap<=4096;cap*=2){s.expand(cap);std::this_thread::yield();}});
  for(int id=0;id<n;++id){
   for(;;){auto r=s.submit(id);if(r==SubmitResult::accepted)break;assert(r==SubmitResult::backpressure);std::this_thread::yield();}
  }
  expander.join();s.close();s.join();
  auto r=s.results();
  for(auto& task:r)assert(task.state==TaskState::completed);
  checkValues(graph,r);
  auto snap=s.stats();assert(snap.expansions>0&&snap.capacity==4096);
  std::cout<<"expand during active scheduling, "<<n<<" tasks: PASS\n";
 }
 // expand() racing close(): every admitted task ends in exactly one terminal
 // state, never-admitted tasks are rejected, nothing is lost or left running.
 for(int round=0;round<200;++round){
  constexpr int n=64;
  std::vector<TaskSpec> graph(n);
  for(int i=0;i<n;++i){graph[i].work=3;if(i)graph[i].parents.push_back((i-1)/2);}
  TaskScheduler s(graph,2,4);s.start();
  std::vector<unsigned char> admitted(n,0);
  std::thread producer([&]{
   for(int id=0;id<n;++id){
    for(;;){
     auto r=s.submit(id);
     if(r==SubmitResult::accepted){admitted[size_t(id)]=1;break;}
     if(r==SubmitResult::closed||r==SubmitResult::terminal)return;
     std::this_thread::yield();
    }
   }
  });
  std::thread expander([&]{for(size_t cap=8;cap<=64;cap*=2){s.expand(cap);std::this_thread::yield();}});
  std::thread closer([&]{std::this_thread::yield();s.close();});
  producer.join();expander.join();closer.join();s.join();
  auto r=s.results();int completed=0,cancelled=0,rejected=0;
  for(int i=0;i<n;++i){
   if(r[size_t(i)].state==TaskState::completed)++completed;
   else if(r[size_t(i)].state==TaskState::cancelled)++cancelled;
   else if(r[size_t(i)].state==TaskState::rejected)++rejected;
   else assert(false); // no task may remain non-terminal after join
   if(admitted[size_t(i)])assert(r[size_t(i)].state==TaskState::completed||r[size_t(i)].state==TaskState::cancelled);
   else assert(r[size_t(i)].state!=TaskState::completed);
  }
  assert(completed+cancelled+rejected==n);
  checkValues(graph,r);
 }
 std::cout<<"expand/close race, 200 rounds, admitted terminal exactly once: PASS\n";
 bool bad=false;try{TaskScheduler s({{{1},0},{{},0}},2,4);}catch(const std::invalid_argument&){bad=true;}assert(bad);
 std::cout<<"dependency/cancel/capacity/expand/close/contention/reference: PASS\n";
}
