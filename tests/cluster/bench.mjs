// Node 24. Only for the isolated host-only network defined by vm.sh.
// Every virtual user receives every broadcast. All timestamps come from this process.
import {writeFileSync} from 'node:fs'
const sleep = ms => new Promise(resolve=>setTimeout(resolve,ms))
const hosts = ['192.168.227.31','192.168.227.32']
const id = () => crypto.randomUUID().replaceAll('-','')
const run = id().slice(0,7)
const rows=[]
const stats = a => {
  a.sort((x,y)=>x-y)
  const q=p=>+a[Math.ceil(a.length*p)-1].toFixed(2)
  return {n:a.length,p50:q(.5),p95:q(.95),p99:q(.99)}
}
function join(i,name,handler){
  return new Promise((resolve,reject)=>{
    const ws=new WebSocket('ws://'+hosts[i%2]+':18560/ws')
    const timeout=setTimeout(()=>{ws.close();reject(Error('join timeout'))},5000)
    ws.onopen=()=>ws.send(JSON.stringify({type:'join',nickname:name,resume:id(),session:id()}))
    ws.onerror=()=>reject(Error('socket error'))
    ws.onmessage=e=>{
      const m=JSON.parse(e.data)
      if(m.type==='welcome'){
        clearTimeout(timeout)
        if(m.node!==['A','B'][i%2])reject(Error('node mismatch'))
        else resolve(ws)
      }else if(m.type==='error'||m.type==='unavailable'){
        clearTimeout(timeout);ws.close();reject(Error(m.msg||m.type))
      }else handler(m,ws)
    }
  })
}
async function trial(n,r){
  const clients=[],ack=[],cross=[],pending=new Map(),sends=new Map(),seen=new Set()
  const prefix=run+'-'+r+'-'+n+'-'
  let duplicates=0,orderErrors=0,finished=0
  for(let i=0;i<n;i++){
    let previous=0
    clients.push(await join(i,prefix+i,(m,ws)=>{
      const now=performance.now()
      if(m.type==='ack'&&pending.has(m.id)){
        ack.push(now-pending.get(m.id));pending.delete(m.id)
      }
      if(m.type==='message'&&sends.has(m.content)){
        const key=i+':'+m.content
        if(seen.has(key)){duplicates++;return}
        if(m.seq<=previous)orderErrors++
        previous=m.seq
        seen.add(key)
        const entry=sends.get(m.content)
        if(m.node!==['A','B'][i%2])cross.push(now-entry.start)
        ws.send(JSON.stringify({type:'received',seq:m.seq}))
        finished=now
      }
    }))
  }
  await sleep(200)
  const begin=performance.now()
  for(let i=0;i<100;i++){
    await sleep(Math.max(0,begin+i*50-performance.now()))
    const content=prefix+'m'+i, mid=id(), start=performance.now()
    pending.set(mid,start);sends.set(content,{start})
    clients[i%n].send(JSON.stringify({type:'chat',id:mid,content}))
  }
  for(let i=0;i<100 && (seen.size<n*100 || ack.length!==100);i++)await sleep(30)
  await sleep(130)
  clients.forEach(c=>c.close())
  const result={clients:n,round:r,offered:100,received:seen.size,missing:n*100-seen.size,
    duplicates,orderErrors,ackMs:stats(ack),crossMs:stats(cross),
    windowMs:+(finished-begin).toFixed(2),deliveriesPerSec:Math.round(1000*seen.size/(finished-begin))}
  rows.push(result)
  console.log(JSON.stringify(result))
  writeFileSync('results.json',JSON.stringify(rows,null,2)+'\n')
  await sleep(600)
  if(ack.length!==100||result.missing||duplicates||orderErrors||cross.length!==50*n)throw Error('incomplete delivery')
}
for(let r=1;r<=3;r++)for(const n of [16,48,96])await trial(n,r)
