// Run after bench.mjs and before tick 23 on VM 31.
import {writeFileSync} from 'node:fs'
const sleep = ms=>new Promise(resolve=>setTimeout(resolve,ms))
const uid=()=>crypto.randomUUID().replaceAll('-','')
const nickname='health-'+uid().slice(0,8),session=uid(),resume=uid(),log=[]
let ws, online=false, epoch='', outage=false, after=0, prior, first, gap
function connect(){
  const s=ws=new WebSocket('ws://192.168.227.31:18560/ws')
  s.onopen=()=>s.send(JSON.stringify({type:'join',nickname,session,resume,reconnect:true}))
  s.onclose=()=>{online=false;ws=null;if(prior)outage=true}
  s.onmessage=e=>{
    const m=JSON.parse(e.data)
    if(m.type==='unavailable'||m.type==='error')s.close()
    if(m.type==='welcome'){
      if(epoch&&epoch!==m.epoch)throw Error('lost epoch')
      epoch=m.epoch;online=true
    }
    if(m.type==='ack'){
      const now=performance.now()
      if(!outage)prior={now,seq:m.seq}
      else if(!first){
        first=m.seq;gap=Math.round(now-prior.now)
        s.send(JSON.stringify({type:'history',before:0}))
      }
      log.push(m.seq)
    }
    if(m.type==='history'){
      const found=m.messages.some(x=>x.seq===prior.seq&&x.nickname===nickname)
      const result={ackGapMs:gap,lastBefore:prior.seq,firstAfter:first,historyRecovered:found}
      console.log(result)
      writeFileSync('switch.json',JSON.stringify(result,null,2)+'\n')
      if(!found||first<=prior.seq)throw Error('recovery check failed')
      after=1
    }
    if(m.type==='message')s.send(JSON.stringify({type:'received',seq:m.seq}))
  }
}
for(let i=0;i<200&&!after;i++){
  if(!ws)connect()
  if(online)ws.send(JSON.stringify({type:'chat',id:uid(),content:nickname+'-'+i}))
  await sleep(500)
}
ws?.close()
if(!after)throw Error('did not observe failover')
