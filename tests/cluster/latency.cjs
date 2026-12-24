// Node 18 + ws 8. Run only via latency.sh. All six clients use one clock.
const WebSocket = require('ws')
const {randomBytes}=require('node:crypto')
const {performance}=require('node:perf_hooks')
const {execFileSync}=require('node:child_process')
const assert=require('node:assert/strict')
const sleep=ms=>new Promise(resolve=>setTimeout(resolve,ms))
const id=()=>randomBytes(16).toString('hex')
const clients=[], pending=new Map(), stats={}, received=new Set()
let room, closing=false
const groups=[0,1,2,3], all=[0,1,2,3,4,5]
const control=(...args)=>execFileSync('redis-cli',['-s',process.cwd()+'/control.sock','--raw',...args],{encoding:'utf8'}).trim()
async function until(fn,what,limit=5000){
  const deadline=performance.now()+limit
  while(!fn()){
    if(performance.now()>deadline)throw Error('timeout: '+what)
    await sleep(8)
  }
}
function join(i){
  const ws=new WebSocket('ws://127.0.0.1:'+(18554+i%2)+'/ws')
  const post=m=>ws.send(JSON.stringify(m))
  const c=clients[i]={ws,post,seq:0,mail:0}
  ws.on('open',()=>post({type:'join',nickname:'lab'+i,session:id(),resume:id()}))
  ws.on('close',()=>{if(!closing)throw Error('unexpected disconnect '+i)})
  ws.on('message',data=>{
    const end=performance.now()
    const m=JSON.parse(data)
    if(m.type==='welcome'){
      assert.equal(m.node,i%2?'B':'A')
      c.uid=m.uid
    }
    if(['error','unavailable','route_error','busy','gap','rejected'].includes(m.type))throw Error(m.type+' '+(m.reason||''))
    if(m.type==='ack'||m.type==='routed'){
      if(m.id===c.creation){room=m.to;return}
      const item=pending.get(m.id)
      assert(item && !item.acked && i===0)
      item.acked=true
      item.stats.acks++
      return
    }
    if(!['message','mail'].includes(m.type))return
    const stream=m.type==='mail'?'mail':'seq'
    assert.equal(m.seq,++c[stream])
    if(m.op==='create'){assert(groups.includes(i));c.room=m.to;return}
    const item=pending.get(m.content)
    assert(item && item.audience.includes(i),'wrong recipient or payload')
    assert.equal(m.node,'A')
    assert.equal(item.kind,m.op||'public')
    const key=i+':'+m.content
    assert(!received.has(key),'duplicate')
    received.add(key)
    item.stats.delivered++
    if(i%2)item.stats.latency.push(end-item.start)
    if(m.type==='message')post({type:'received',seq:m.seq})
  })
}
async function trial(key,count){
  const kinds=['public','dm','group']
  const rows=kinds.map((kind,i)=>stats[key+'-'+kind]={
    sent:count,expected:count*[6,2,4][i],acks:0,delivered:0,latency:[]})
  for(let n=0;n<count;n++)for(let i=0;i<3;i++){
    const kind=kinds[i], mid=id()
    const request={id:mid,content:mid,type:i?'route':'chat'}
    if(i){request.op=kind;request.to=i===1?clients[1].uid:room}
    pending.set(mid,{kind,stats:rows[i],audience:[all,[0,1],groups][i],start:performance.now()})
    clients[0].post(request)
    await sleep(55)
  }
  await until(()=>rows.every(r=>r.acks===count&&r.delivered===r.expected),key)
}
async function main(){
  all.forEach(join)
  await until(()=>clients.every(c=>c.uid),'welcome')
  const sender=clients[0]
  sender.creation=id()
  sender.post({type:'route',op:'create',id:sender.creation,title:'lab',invite:groups.slice(1).map(j=>clients[j].uid)})
  await until(()=>room&&groups.every(i=>clients[i].room===room),'group')
  const subs=()=>Number(control('PUBSUB','NUMSUB','dais:notify:public').split('\n')[1])
  const subscribers=subs()
  if(process.argv[2]==='loss'){
    assert.equal(subscribers,2)
    assert.equal(Number(control('CLIENT','KILL','TYPE','pubsub')),2)
    await trial('disconnected',6)
    assert.equal(subs(),0)
    await until(()=>subs()===2,'resubscribe',8000)
    await trial('restored',6)
  }else{
    await trial('warmup',4)
    await trial('measure',50)
    delete stats['warmup-public'];delete stats['warmup-dm'];delete stats['warmup-group']
  }
  await sleep(200)
  for(const r of Object.values(stats)){
    assert.equal(r.delivered,r.expected)
    assert.equal(r.acks,r.sent)
    const a=r.latency.sort((x,y)=>x-y)
    assert.equal(a.length,r.expected/2)
    r.cross=a.length
    for(const p of [50,95,99])r['p'+p]=+a[Math.ceil(p*a.length/100)-1].toFixed(2)
    delete r.latency
  }
  closing=true
  clients.forEach(c=>c.ws.close())
  console.log(JSON.stringify({subscribers,stats}))
}
main().catch(e=>{console.error(e);process.exit(1)})
