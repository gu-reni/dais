"""Only run against tests/fault_lab.sh with a separate dais-router."""
import os
from pathlib import Path
from subprocess import PIPE, Popen
import sys

from playwright.sync_api import expect, sync_playwright
from reconnect import join, send


def check(lab):
    def command(action):
        lab.stdin.write((action+'\n').encode())
        lab.stdin.flush()
        assert lab.stdout.readline().strip()==b'done'

    assert lab.stdout.readline().strip()==b'ready'
    with sync_playwright() as w:
        browser=w.chromium.launch(channel='chrome',headless=True)

        def client(port,name):
            p=browser.new_page()
            p.set_default_timeout(9000)
            p.goto(f'http://127.0.0.1:{port}/')
            join(p,name)
            p.evaluate("""() => {
                window.initial=socket
                window.events=[]
                socket.addEventListener("message",e=>events.push(JSON.parse(e.data)))
            }""")
            return p

        a=client(18544,'小戴')
        b=client(18545,'林夏')
        other=client(18544,'海风')
        a.get_by_role('button',name='与林夏单聊').click()
        send(a,'正常投递')
        b.locator('.thread').filter(has_text='小戴').click()
        expect(b.locator('article p')).to_have_text(['正常投递'])

        b.locator('.traceLink').first.click()
        expect(b.locator('#transport')).to_have_text('RPC → Redis')
        for width in (390,1280):
            b.set_viewport_size({'width':width,'height':844})
            assert b.evaluate("document.documentElement.scrollWidth<=innerWidth")
            if os.getenv('DAIS_SCREENSHOTS'):
                b.screenshot(path=Path(os.environ['DAIS_SCREENSHOTS'])/f'rpc-{width}.png')
        b.keyboard.press('Escape')
        command('pause-router')
        try:
            a.fill('#text','路由超时')
            a.press('#text','Enter')
            a.wait_for_function("events.some(m=>m.type==='busy'&&m.id===pending[0]?.id)")
            expect(b.locator('article p')).to_have_count(1)
            send(other,'同网关公共频道仍可用')
            b.wait_for_function("events.some(m=>m.content==='同网关公共频道仍可用')")
        finally:
            command('resume-router')
        expect(a.locator('#pending')).to_contain_text('已接收 2 条',timeout=12000)
        expect(b.locator('article p')).to_have_text(['正常投递','路由超时'])
        print('PASS: stalled RPC, timed retry, public traffic, single delivery')

        command('stop-router')
        b.fill('#text','重启后投递')
        b.press('#text','Enter')
        b.wait_for_function("events.some(m=>m.type==='busy'&&m.id===pending[0]?.id)")
        expect(a.locator('article p')).to_have_count(2)
        send(other,'公共频道继续发送')
        command('start-router')
        expect(b.locator('#pending')).to_contain_text('已接收 1 条',timeout=12000)
        expect(a.locator('article p')).to_have_text(['正常投递','路由超时','重启后投递'])
        send(a,'路由已恢复')
        expect(b.locator('article p')).to_have_text(['正常投递','路由超时','重启后投递','路由已恢复'])
        for p in (a,b,other):
            assert p.evaluate('initial===socket&&online')
        assert not other.evaluate("events.some(m=>m.type==='mail')")
        print('PASS: process restart, original sockets retained, no private frames to outsider')
        browser.close()


if __name__=='__main__':
    script=Path(__file__).with_name('fault_lab.sh')
    with Popen(['bash',str(script),sys.argv[1]],env=dict(os.environ,DAIS_TEST_RPC='1'),
               stdin=PIPE,stdout=PIPE) as lab:
        try:
            check(lab)
        finally:
            lab.stdin.close()
            lab.wait(timeout=10)
