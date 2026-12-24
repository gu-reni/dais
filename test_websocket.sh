#!/usr/bin/env bash
# Read-only smoke check. Needs Node.js and the ws package.
set -euo pipefail
cd "$(dirname "$0")"
node - "${1:-8088}" <<'JS'
const WebSocket=require('ws')
const port=Number(process.argv[2])
if(!Number.isInteger(port)||port<1||port>65535)throw Error('Expected a local port')
const ws=new WebSocket('ws://127.0.0.1:'+port+'/ws')
const timeout=setTimeout(()=>{throw Error('No pong')},5000)
ws.on('open',()=>ws.send('{"type":"ping"}'))
ws.on('message',raw=>{
  const m=JSON.parse(raw)
  if(m.type!=='pong')throw Error('Unexpected reply '+m.type)
  clearTimeout(timeout)
  console.log('PASS: WebSocket pong')
  ws.close()
})
JS
