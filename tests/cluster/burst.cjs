// Same-machine dual gateway test. Only started inside the disposable latency.sh lab.
const WebSocket=require('ws')
const assert=require('node:assert/strict')
const {randomBytes}=require('node:crypto')
const {performance}=require('node:perf_hooks')
const id=()=>randomBytes(16).toString('hex')
const sleep=ms=>new Promise(resolve=>setTimeout(resolve,ms))
const node=i=>i%2?'B':'A'
const clients=[], calls=new Map(), rooms=new Map()
let closing=false
async function waitFor(test,label){
  const until=performance.now()+8000
  while(!test()){
    if(performance.now()>until)throw Error('timeout '+label)
    await sleep(5)
  }
}
function join(i){
  const ws=new WebSocket('ws://127.0.0.1:'+(18554+i%2)+'/ws')
  const c={i,ws,post:m=>ws.send(JSON.stringify(m)),seq:0,group:Math.floor(i/4),order:[]}
  clients.push(c)
  ws.on('open',()=>c.post({type:'join',nickname:'burst'+i,session:id(),resume:id()}))
  ws.on('close',()=>{if(!closing)throw Error('disconnect '+i)})
  ws.on('message',raw=>{
    const at=performance.now(), m=JSON.parse(raw)
    if(['error','unavailable','busy','gap','route_error','rejected','message'].includes(m.type))
      throw Error('unexpected '+m.type+' '+(m.reason||''))
    if(m.type==='welcome'){assert.equal(m.node,node(i));c.uid=m.uid}
    if(m.type==='routed'){
      if(m.id===c.creation){rooms.set(c.group,m.to);return}
      const job=calls.get(m.id)
      assert(job && job.from===i && !job.ack)
      job.ack=true
    }
    if(m.type!=='mail')return
    assert.equal(m.seq,++c.seq)
    if(m.op==='create'){assert(!c.room);c.room=m.to;return}
    const job=calls.get(m.content)
    assert(job && job.targets.delete(i),'duplicate or wrong recipient')
    assert.equal(m.op,job.kind)
    assert.equal(m.node,node(job.from))
    if(job.kind==='group')c.order.push(m.content)
    if(node(job.from)!==node(i))job.cross.push(at-job.at)
  })
}
async function run(){
  for(let i=0;i<96;i++)join(i)
  await waitFor(()=>clients.every(c=>c.uid),'join')
  for(const c of clients.filter(c=>c.i%4===0)){
    c.creation=id()
    c.post({type:'route',op:'create',id:c.creation,title:'lab'+c.group,
      invite:clients.slice(c.i+1,c.i+4).map(d=>d.uid)})
  }
  await waitFor(()=>rooms.size===24&&clients.every(c=>c.room===rooms.get(c.group)),'create')
  for(let round=0;round<10;round++){
    const jobs=[]
    for(const c of clients){
      const direct=round%2===0, key=id(), base=c.group*4
      const targets=direct?[c.i,c.i^1]:[base,base+1,base+2,base+3]
      const job={from:c.i,kind:direct?'dm':'group',targets:new Set(targets),cross:[],at:performance.now()}
      jobs.push(job)
      calls.set(key,job)
      c.post({type:'route',op:job.kind,id:key,content:key,to:direct?clients[c.i^1].uid:c.room})
    }
    await waitFor(()=>jobs.every(j=>j.ack&&!j.targets.size),'burst '+round)
    await sleep(100)
  }
  for(const c of clients){
    assert.equal(c.order.length,20)
    assert.deepEqual(c.order,clients[c.group*4].order)
    assert.equal(c.seq,31) // creation + 10 DM + 20 group
  }
  const stats={}
  for(const kind of ['dm','group']){
    const jobs=[...calls.values()].filter(j=>j.kind===kind)
    const samples=jobs.flatMap(j=>j.cross).sort((a,b)=>a-b)
    const q=p=>+samples[Math.ceil(p*samples.length)-1].toFixed(2)
    assert.equal(samples.length,kind==='dm'?480:960)
    stats[kind]={sent:jobs.length,acks:jobs.filter(j=>j.ack).length,
      delivered:samples.length*2,cross:samples.length,p50:q(.5),p95:q(.95),p99:q(.99)}
  }
  closing=true
  clients.forEach(c=>c.ws.close())
  console.log(JSON.stringify({clients:clients.length,groups:rooms.size,stats}))
}
run().catch(e=>{console.error(e);process.exit(1)})
