"""Four isolated browser sessions in tests/fault_lab.sh. No public messages."""
from pathlib import Path
from subprocess import Popen, PIPE
import os
import sys

from playwright.sync_api import sync_playwright, expect
from reconnect import join, send


def check(lab):
    assert lab.stdout.readline().strip() == b'ready'
    with sync_playwright() as w:
        b = w.chromium.launch(channel="chrome", headless=True)
        errors = []

        def client(port, name):
            page = b.new_page(viewport={"width": 1280, "height": 880})
            page.set_default_timeout(9000)
            page.on("pageerror", lambda e: errors.append(str(e)))
            page.add_init_script("""window.framesSeen=[];
                window.WebSocket=class extends WebSocket {
                  constructor(...args) {
                    super(...args)
                    this.addEventListener('message',e=>framesSeen.push(JSON.parse(e.data)))
                  }
                }""")
            page.goto(f"http://127.0.0.1:{port}/")
            join(page, name)
            return page

        def choose(page, name):
            page.locator('.thread').filter(has_text=name).click()
            expect(page.locator('#roomName')).to_have_text(name)

        def capture(page, name):
            assert page.evaluate('document.documentElement.scrollWidth<=innerWidth')
            if os.getenv('DAIS_SCREENSHOTS'):
                page.screenshot(path=Path(os.environ['DAIS_SCREENSHOTS'])/(name+'.png'))

        a = client(18547, '林夏')
        b2 = client(18545, '小戴')
        c = client(18544, '海风')
        d = client(18545, '阿辰')
        expect(a.locator('#status')).to_contain_text('网关 A')
        expect(b2.locator('#status')).to_contain_text('网关 B')
        a.fill('#text', '公共草稿')
        a.get_by_role('button', name='与小戴单聊').click()
        send(a, '下午可以一起试一下跨网关收发吗？')
        choose(b2, '林夏')
        expect(b2.locator('article p')).to_have_text(['下午可以一起试一下跨网关收发吗？'])
        send(b2, '可以，我现在连的是网关 B。')
        expect(a.locator('article p').last).to_have_text('可以，我现在连的是网关 B。')
        a.locator('.traceLink').last.click()
        expect(a.locator('#kind')).to_contain_text('跨网关')
        capture(a, 'direct')
        a.keyboard.press('Escape')
        a.fill('#text', '私聊草稿')
        choose(a, '公共频道')
        expect(a.locator('#text')).to_have_value('公共草稿')
        expect(a.locator('article')).to_have_count(0)
        choose(a, '小戴')
        expect(a.locator('#text')).to_have_value('私聊草稿')
        # Retry a dropped ACK after switching tabs. Neither copy can become public.
        a.evaluate("""() => {
            const handle=socket.onmessage
            let drop=true
            socket.onmessage=e=>{
              if(drop && JSON.parse(e.data).type==='routed'){drop=false;return}
              handle(e)
            }
        }""")
        send(a, '只发一次')
        choose(a, '公共频道')
        expect(a.locator('#pending')).to_contain_text('已接收 2 条', timeout=16000)
        expect(b2.locator('article p').filter(has_text='只发一次')).to_have_count(1)
        expect(a.locator('article')).to_have_count(0)
        assert all(secret not in p.evaluate("JSON.stringify(framesSeen)")
                   for p in [c,d] for secret in ['只发一次','跨网关收发吗'])
        print('PASS: direct route, raw frame isolation, drafts, lost ACK, idempotent retry',flush=True)
        a.click('#newGroup')
        a.fill('#groupTitle','项目联调')
        for who in ['小戴','海风']:
            a.locator('#choices label').filter(has_text=who).click()
        a.click('#doGroup')
        expect(a.locator('#roomName')).to_have_text('项目联调')
        choose(b2, '项目联调')
        choose(c, '项目联调')
        send(a, '大家现在都能收到吗？')
        send(b2, '收到了，消息顺序正常。')
        send(c, '我来验证断线补收。')
        expect(a.locator('article p')).to_have_count(3)
        room = a.evaluate('tabs.get(current).to')
        d.evaluate("""room=>socket.send(JSON.stringify({type:'route',op:'group',
           id:token(),to:room,content:'not allowed'}))""",room)
        d.wait_for_function("framesSeen.some(x=>x.type==='route_error'&&x.reason==='forbidden')")
        d.click('#past')
        expect(d.locator('#pastState')).to_contain_text('还没有')
        d.keyboard.press('Escape')
        assert '项目联调' not in d.evaluate('JSON.stringify(framesSeen)')
        assert '大家现在' not in d.evaluate('JSON.stringify(framesSeen)')
        assert 'not allowed' not in a.evaluate('JSON.stringify(framesSeen)')
        for width in (1280,390,320):
            a.set_viewport_size({'width':width,'height':844})
            capture(a,'group-'+str(width))
        a.click('#panel')
        capture(a,'drawer')
        a.keyboard.press('Escape')
        a.set_viewport_size({'width':1280,'height':880})
        c.click('#groupInfo')
        c.click('#doGroup')
        expect(c.locator('#text')).to_be_disabled()
        expect(b2.locator('#groupInfo')).to_have_text('成员 2')
        send(b2,'退群之后的消息')
        expect(a.locator('article p').last).to_have_text('退群之后的消息')
        assert '退群之后' not in c.evaluate('JSON.stringify(framesSeen)')
        print('PASS: group membership, server rejection, public history, leave, desktop/mobile',flush=True)
        c.click('#exit')
        expect(b2.locator('#count')).to_contain_text('3')
        # Kill only the disposable lab's gateway. Keep this page and its session.
        a.evaluate("window.origConnect=connect;connect=()=>{}")
        lab.stdin.write(b"crash-a\n")
        lab.stdin.flush()
        assert lab.stdout.readline().strip()==b'done'
        expect(a.locator('#reconnect')).to_be_visible()
        send(b2,'网关停机期间的群消息')
        choose(b2,'林夏')
        send(b2,'网关停机期间的私信')
        a.evaluate("connect=window.origConnect")
        a.click('#reconnect')
        expect(a.locator('#status')).to_contain_text('网关 B',timeout=16000)
        expect(a.locator('article p').last).to_have_text('网关停机期间的群消息')
        choose(a,'小戴')
        expect(a.locator('article p').last).to_have_text('网关停机期间的私信')
        expect(a.locator('article p').filter(has_text='只发一次')).to_have_count(1)
        a.locator('.traceLink').last.click()
        expect(a.locator('#kind')).to_contain_text('离线补收')
        a.keyboard.press('Escape')
        a.click('#exit')
        expect(b2.locator('#count')).to_contain_text('2')
        join(a,'林夏')
        expect(a.locator('.thread')).to_have_count(1)
        send(b2,'发给原会话')
        send(d,'公开验证')
        expect(a.locator('article p')).to_have_text(['公开验证'])
        expect(a.locator('.thread')).to_have_count(1)
        # Hold a fresh receiver offline past the shared inbox window.
        d.get_by_role('button', name='与林夏单聊').click()
        send(d,'确定新会话')
        choose(a,'阿辰')
        expect(a.locator('article p')).to_have_text(['确定新会话'])
        a.evaluate("window.origConnect=connect;connect=()=>{};socket.close()")
        expect(a.locator('#reconnect')).to_be_visible()
        d.evaluate("""async () => {
          for(let i=1;i<=35;i++) {
            socket.send(JSON.stringify({type:'route',op:'dm',to:tabs.get(current).to,
              id:token(),content:'补收窗口 '+i}))
            await new Promise(r=>setTimeout(r,90))
          }
        }""")
        expect(d.locator('article p').last).to_have_text('补收窗口 35')
        a.evaluate("connect=window.origConnect")
        a.click('#reconnect')
        expect(a.locator('article p').last).to_have_text('补收窗口 35')
        expect(a.locator('#routeNote')).to_contain_text('超出补收范围')
        assert a.locator('article p').all_text_contents()==['确定新会话']+[
            '补收窗口 '+str(i) for i in range(4,36)]
        print('PASS: bounded replay of 32/35, gap notice and ordered batches')
        assert not errors,errors
        b.close()
        print('PASS: gateway change A to B, directed replay, nickname reuse, public chat')


if __name__ == '__main__':
    with Popen(['bash',str(Path(__file__).with_name('fault_lab.sh')),sys.argv[1]],
               stdin=PIPE,stdout=PIPE) as lab:
        try:
            check(lab)
        finally:
            lab.stdin.close()
            lab.wait(timeout=10)
