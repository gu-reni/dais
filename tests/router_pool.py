"""Run with two isolated Linux gateways, never against the public room."""
import os
import sys
from pathlib import Path
from subprocess import PIPE, Popen

from playwright.sync_api import expect, sync_playwright
from reconnect import join, send


def check(lab):
    def command(action):
        lab.stdin.write((action+'\n').encode())
        lab.stdin.flush()
        assert lab.stdout.readline().strip() == b'done'

    assert lab.stdout.readline().strip() == b'ready'
    with sync_playwright() as w:
        browser = w.chromium.launch(channel='chrome')
        errors = []

        def page(port, width):
            p = browser.new_page(viewport={'width': width, 'height': 844})
            p.set_default_timeout(12500)
            p.on('pageerror', lambda e: errors.append(str(e)))
            p.goto(f'http://127.0.0.1:{port}/')
            return p

        def capture(p, name):
            assert p.evaluate('document.documentElement.scrollWidth<=innerWidth')
            assert p.evaluate('cluster.scrollWidth<=cluster.clientWidth')
            if os.getenv('DAIS_SCREENSHOTS'):
                p.screenshot(path=str(Path(os.environ['DAIS_SCREENSHOTS']) / (name+'.png')))

        observer = page(18545, 390)
        observer.click('#login .clusterLink')
        status = observer.locator('#healthState')
        expect(status).to_have_text('服务正常', timeout=11000)
        expect(observer.locator('.healthNode strong')).to_have_text(
            ['路由 R1 · 2 个副本可用', '路由 R2 · 2 个副本可用'])
        capture(observer, 'pool-mobile')
        a, b = page(18544, 1280), page(18545, 1280)
        for p, name in [(a, '林夏'), (b, '海风')]:
            join(p, name)
            p.evaluate("""() => {
                window.first=socket; window.observed=[]
                socket.addEventListener('message', e=>observed.push(JSON.parse(e.data)))
            }""")
        a.get_by_role('button', name='与海风单聊').click()
        send(a, '首条消息')
        b.locator('.thread').filter(has_text='林夏').click()
        send(b, '另一副本回复')
        a.fill('#text', '保留草稿')
        a.locator('.thread').first.click()
        expect(a.locator('.draftMark')).to_be_visible()
        a.locator('.thread').filter(has_text='海风').click()
        expect(a.locator('#text')).to_have_value('保留草稿')
        a.click('#traceToggle')
        a.click('#trace .clusterLink')
        expect(a.locator('#healthState')).to_have_text('服务正常', timeout=9000)
        capture(a, 'pool-desktop')
        a.keyboard.press('Escape')
        expect(a.locator('#trace')).to_be_visible()
        a.keyboard.press('Escape')
        print('PASS: active/active, mobile, desktop, modal focus, drafts', flush=True)

        command('pause-r1')
        try:
            send(a, '路由卡顿后切换')
            a.wait_for_function("observed.some(m=>m.type==='routed'&&observed.some(x=>x.type==='busy'&&x.id===m.id))")
            expect(status).to_have_text('部分服务降级', timeout=11000)
            expect(observer.locator('.healthNode strong').first).to_have_text('路由 R2 · 1 个副本可用', timeout=9000)
            observer.wait_for_function("""() => {
              const cells=document.querySelectorAll('.healthGrid b')
              return +cells[2].textContent>=1 && +cells[3].textContent>=1
            }""")
            capture(observer, 'pool-degraded')
        finally:
            command('resume-r1')
        expect(status).to_have_text('服务正常', timeout=11000)
        print('PASS: timeout, failover, original ID, counters and recovery', flush=True)
        command('start-r3')
        expect(observer.locator('.healthNode strong').last).to_contain_text('3 个副本', timeout=10000)
        command('stop-r1')
        command('stop-r2')
        send(a, '新副本接管')
        expect(observer.locator('.healthNode strong').last).to_have_text('路由 R3 · 1 个副本可用', timeout=9000)
        command('stop-r3')
        b.fill('#text', '全停恢复')
        b.press('#text', 'Enter')
        b.wait_for_function("observed.some(m=>m.type==='busy'&&m.id===pending[0]?.id)")
        a.locator('.thread').first.click()
        send(a, '公共频道仍然可用')
        expect(observer.locator('.healthNode strong').last).to_contain_text('等待恢复', timeout=9000)
        command('start-r2')
        a.locator('.thread').filter(has_text='海风').click()
        for p in [a, b]:
            expect(p.locator('article p')).to_have_text(
                ['首条消息', '另一副本回复', '路由卡顿后切换', '新副本接管', '全停恢复'], timeout=11000)
            assert p.evaluate('online && socket===first')
        command('start-r1')
        expect(status).to_have_text('服务正常', timeout=12000)
        print('PASS: discover third replica, total outage, retry, no duplicate rendering', flush=True)
        command('crash-a')
        expect(observer.locator('.healthNode strong').first).to_have_text('暂无心跳', timeout=16000)
        observer.keyboard.press('Escape')
        expect(observer.locator('#login .clusterLink')).to_be_focused()
        assert not errors, errors
        print('PASS: gateway TTL expires and monitoring closes cleanly', flush=True)
        browser.close()


if __name__ == '__main__':
    with Popen(['bash', str(Path(__file__).with_name('fault_lab.sh')), sys.argv[1]],
               env=dict(os.environ, DAIS_TEST_POOL='1'), stdin=PIPE, stdout=PIPE) as lab:
        try:
            check(lab)
        finally:
            lab.communicate(input=b'quit\n', timeout=12)
