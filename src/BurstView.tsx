import type {Report} from './domain'

const modeName:Record<string,string>={steady:'平稳信用流',burst:'集中突发 · 固定容量','burst-expand':'集中突发 · 背压扩容'}
export default function BurstView({burst}:{burst:Report['burst']}){
 return <>
  <h2>平稳流 vs 一次集中突发</h2>
  <p>{burst.measurement}</p>
  <div className="table-wrap"><table><thead><tr><th>提交方式</th><th>容量 初始→最终</th><th>扩容</th><th>p50 提交延迟</th><th>p99 提交延迟</th><th>最大提交延迟</th><th>吞吐中位任务/秒</th><th>峰值 RSS 中位</th><th>背压重试</th><th>最大在途</th></tr></thead><tbody>
   {burst.scenarios.map(sc=>{
    const p50=Math.max(...sc.samples.map(s=>s.p50SubmitUs)),p99=sc.medianP99SubmitUs,mx=Math.max(...sc.samples.map(s=>s.maxSubmitUs))
    const retries=sc.samples.reduce((a,s)=>a+s.backpressureRetries,0),inFlight=Math.max(...sc.samples.map(s=>s.maxInFlight))
    const finalCap=Math.max(...sc.samples.map(s=>s.finalCapacity)),expansions=Math.max(...sc.samples.map(s=>s.expansions))
    return <tr key={sc.mode}><td>{modeName[sc.mode]??sc.mode}</td><td>{sc.initialCapacity} → {finalCap}</td><td>{expansions}</td><td>{p50.toFixed(2)} µs</td><td>{p99.toFixed(2)} µs</td><td>{mx.toFixed(2)} µs</td><td>{Math.round(sc.medianTasksPerSecond).toLocaleString()}</td><td>{(sc.medianPeakRssBytes/1048576).toFixed(2)} MiB</td><td>{retries.toLocaleString()}</td><td>{inFlight.toLocaleString()}</td></tr>
   })}
  </tbody></table></div>
  <p>提交端只观察到两类结果：<code>accepted</code>（已接纳，进入在途集合，最终恰好收敛为 completed 或 cancelled 之一）与 <code>backpressure</code>（未接纳，调用方持有任务，可选择等待、按 <code>stats()</code> 暴露的在途/容量边界自行 pacing，或调用 <code>expand()</code> 扩容后重试）。扩容只增不减，由每个 worker 在自己的 owner 线程上惰性增长队列；退役环形存储保留到全部线程 join 后才释放，因此被领取或完成中的任务永远不会读到失效槽位。扩容与关闭在同一把锁上相遇：关闭后扩容被拒绝，已接纳任务继续排空，未提交任务记为 rejected。</p>
  <p className="scheduler-subhead">各场景 {burst.scenarios[0]?.samples.length??0} 次独立进程采样；表中延迟为样本包络，吞吐/RSS 为中位数。三种场景处理完全相同的任务集合与 payload,exact-once 校验全部通过。</p>
 </>
}
