#include "scheduler.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <vector>
#include <sys/resource.h>

// Submission-pattern benchmark on one identical independent-task workload:
//   steady       producers pace themselves on credit (inFlight below half the
//                initial capacity) so every submit is admitted immediately;
//   burst        all producers submit at once against the fixed capacity and
//                busy-retry on backpressure (the pre-expansion behavior);
//   burst-expand all producers submit at once and double the admission
//                capacity on backpressure via expand(), up to the task count.
// Submission latency is caller-side: first submit attempt of a task until its
// acceptance. Pacing wait in steady mode happens before the first attempt and
// is not counted. A monitor thread samples stats() every 200 us for max
// in-flight. Every sample verifies each task result against the serial
// reference; admitted tasks must all reach exactly one terminal state.
using Clock=std::chrono::steady_clock;
double cpuSeconds(const rusage& u){return u.ru_utime.tv_sec+u.ru_utime.tv_usec*1e-6+u.ru_stime.tv_sec+u.ru_stime.tv_usec*1e-6;}
unsigned long long parse(const char* arg){
 std::string text(arg);if(text.empty()||text.find_first_not_of("0123456789")!=std::string::npos)throw std::invalid_argument("decimal parameters only");
 return std::stoull(text);
}
int main(int argc,char**argv){try{
 if(argc!=7)throw std::invalid_argument("usage: burst-runner steady|burst|burst-expand TASKS WORKERS CAPACITY PRODUCERS WORK");
 std::string mode=argv[1];
 auto rawN=parse(argv[2]),rawWorkers=parse(argv[3]),rawCapacity=parse(argv[4]),rawProducers=parse(argv[5]),rawWork=parse(argv[6]);
 if((mode!="steady"&&mode!="burst"&&mode!="burst-expand")||rawN<1||rawN>100000||rawWorkers<1||rawWorkers>32||rawCapacity<1||rawCapacity>rawN||rawProducers<1||rawProducers>32||rawWork>10000)throw std::invalid_argument("input outside bounded workload");
 int n=int(rawN),workerCount=int(rawWorkers),capacity=int(rawCapacity),producerCount=int(rawProducers);
 unsigned work=unsigned(rawWork);
 std::vector<TaskSpec> specs(n);
 for(int i=0;i<n;++i)specs[i].work=work;
 std::vector<uint64_t> reference(n);
 for(int i=0;i<n;++i)reference[i]=taskPayload(uint64_t(i),work);
 TaskScheduler scheduler(specs,workerCount,capacity);
 rusage before{},after{};getrusage(RUSAGE_SELF,&before);auto start=Clock::now();scheduler.start();
 auto deadline=start+std::chrono::seconds(30);
 std::atomic<bool> timedOut{false},bad{false},done{false};
 std::atomic<size_t> retries{0},maxInFlight{0};
 std::thread monitor([&]{
  while(!done.load()){
   size_t inFlight=scheduler.stats().inFlight,cur=maxInFlight.load();
   while(inFlight>cur&&!maxInFlight.compare_exchange_weak(cur,inFlight));
   std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
 });
 std::vector<std::vector<uint64_t>> latencies(producerCount);
 std::vector<std::thread> producers;
 for(int p=0;p<producerCount;++p)producers.emplace_back([&,p]{
  auto& lat=latencies[p];lat.reserve(size_t(n)/producerCount+1);
  for(int id=p;id<n;id+=producerCount){
   if(mode=="steady"){
    for(;;){
     auto s=scheduler.stats();
     if(s.inFlight*2<s.capacity)break;
     if(Clock::now()>deadline){timedOut=true;return;}
     std::this_thread::yield();
    }
   }
   auto t0=Clock::now();
   for(;;){
    auto result=scheduler.submit(id);
    if(result==SubmitResult::accepted){lat.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-t0).count());break;}
    if(result!=SubmitResult::backpressure){bad=true;return;}
    retries.fetch_add(1);
    if(mode=="burst-expand"){
     auto s=scheduler.stats();
     if(s.capacity<size_t(n))scheduler.expand(std::min(s.capacity*2,size_t(n)));
    }
    if(Clock::now()>deadline){timedOut=true;return;}
    std::this_thread::yield();
   }
  }
 });
 for(auto& t:producers)t.join();
 scheduler.close();scheduler.join();
 done=true;monitor.join();
 auto wall=std::chrono::duration<double>(Clock::now()-start).count();getrusage(RUSAGE_SELF,&after);
 auto results=scheduler.results();int completed=0,cancelled=0,rejected=0,mismatches=0;
 uint64_t checksum=0,expected=0;
 for(int i=0;i<n;++i){
  auto& r=results[i];
  if(r.state==TaskState::completed){++completed;checksum+=r.value;expected+=reference[i];if(r.value!=reference[i])++mismatches;}
  else if(r.state==TaskState::cancelled)++cancelled;
  else if(r.state==TaskState::rejected)++rejected;
  else ++mismatches;
 }
 std::vector<uint64_t> all;all.reserve(size_t(n));
 for(auto& v:latencies)all.insert(all.end(),v.begin(),v.end());
 std::sort(all.begin(),all.end());
 auto percentile=[&](size_t pct){return all.empty()?0.0:all[std::min(all.size()-1,all.size()*pct/100)]/1000.0;};
 double p50=percentile(50),p99=percentile(99),maxUs=all.empty()?0.0:all.back()/1000.0;
 auto snap=scheduler.stats();
 #ifdef __APPLE__
 auto rss=after.ru_maxrss;
 #else
 auto rss=after.ru_maxrss*1024;
 #endif
 bool exact=!timedOut&&!bad&&completed==n&&cancelled==0&&rejected==0&&mismatches==0&&checksum==expected;
 std::cout<<"{\"mode\":\""<<mode<<"\",\"tasks\":"<<n<<",\"workers\":"<<workerCount
  <<",\"initialCapacity\":"<<capacity<<",\"finalCapacity\":"<<snap.capacity
  <<",\"producers\":"<<producerCount<<",\"work\":"<<work
  <<",\"wallSeconds\":"<<wall<<",\"cpuSeconds\":"<<(cpuSeconds(after)-cpuSeconds(before))
  <<",\"tasksPerSecond\":"<<(completed/wall)
  <<",\"p50SubmitUs\":"<<p50<<",\"p99SubmitUs\":"<<p99<<",\"maxSubmitUs\":"<<maxUs
  <<",\"maxInFlight\":"<<maxInFlight.load()<<",\"expansions\":"<<snap.expansions
  <<",\"backpressureRetries\":"<<retries.load()<<",\"peakRssBytes\":"<<rss
  <<",\"completed\":"<<completed<<",\"cancelled\":"<<cancelled<<",\"rejected\":"<<rejected
  <<",\"mismatches\":"<<mismatches<<",\"checksum\":\""<<checksum<<"\",\"expectedChecksum\":\""<<expected
  <<"\",\"exactOnce\":"<<(exact?"true":"false")<<"}\n";
 return exact?0:1;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
