"""Run only with the bundled, disposable A/B lab, never a public chat."""
from pathlib import Path
from subprocess import Popen, PIPE
import sys
from playwright.sync_api import sync_playwright, expect
from reconnect import join, send


def check(lab):
    def command(action):
        lab.stdin.write((action + '\n').encode())
        lab.stdin.flush()
        assert lab.stdout.readline().strip() == b'done'

    assert lab.stdout.readline().strip() == b'ready'
    with sync_playwright() as w:
        browser = w.chromium.launch(channel="chrome", headless=True)
        a, b = browser.new_page(), browser.new_page()
        errors = []
        for page, port in [(a, 18547), (b, 18545)]:
            page.on('pageerror', lambda error: errors.append(str(error)))
            page.set_default_timeout(16000)
            page.goto(f"http://127.0.0.1:{port}/")
        join(a, '甲')
        join(b, '乙')
        expect(a.locator('#status')).to_contain_text('网关 A')
        # Redis accepts the message. Drop all responses to A so it cannot
        # know the outcome. Its retry must use the original client ID.
        a.evaluate("socket.onmessage = () => {}")
        a.fill('#text','确认丢失')
        a.press('#text','Enter')
        expect(b.locator('article p')).to_have_text(['确认丢失'])
        expect(a.locator('#pending')).to_contain_text('等待确认')
        command('crash-a')
        send(b, '切换期间')
        expect(a.locator('#status')).to_contain_text('网关 B', timeout=12000)
        expect(a.locator('#pending')).to_contain_text('已接收 1 条')
        expect(a.locator('article p')).to_have_text(['确认丢失','切换期间'])
        expect(a.locator('article.mine .receipt')).to_have_count(1)
        send(a,'切换成功')
        expect(b.locator('article p')).to_have_text(['确认丢失','切换期间','切换成功'])
        print("PASS: kill -9 A, failover to B, ACK loss, replay, single append")
        # Simulate a client that received a frame but disconnected before
        # it could acknowledge. Replayed frames must not duplicate the UI.
        a.evaluate("""() => {
          const send=socket.send.bind(socket)
          socket.send=data=>{if(JSON.parse(data).type!=='received')send(data)}
        }""")
        send(b,'回执丢失')
        expect(a.locator('article p').last).to_have_text('回执丢失')
        a.fill('#text','保留草稿')
        a.evaluate("socket.close()")
        expect(a.locator('#reconnect')).to_be_visible()
        expect(a.locator('#reconnect')).to_be_hidden(timeout=12000)
        expect(a.locator('#text')).to_have_value('保留草稿')
        send(b, '恢复后')
        expect(a.locator('article p')).to_have_count(5)
        print('PASS: lost receipt, deduplicated replay, draft retained')
        a.evaluate("socket.onmessage = () => {}")
        a.fill('#text','存储重置前')
        a.press('#text','Enter')
        expect(b.locator('article p').last).to_have_text('存储重置前')
        command('stop-store')
        expect(a.locator('#reconnect')).to_be_visible(timeout=6000)
        a.fill('#text','等待存储恢复')
        a.press('#text','Enter')
        command('restart-store')
        expect(a.locator('#unconfirmed')).to_contain_text('1',timeout=18000)
        expect(a.locator('article p').last).to_have_text('等待存储恢复',timeout=18000)
        expect(a.locator('article p')).to_have_count(6)
        a.click('#unconfirmed')
        expect(a.locator('#unsureList')).to_contain_text('存储重置前')
        a.keyboard.press('Escape')
        expect(b.locator('#status')).to_contain_text('网关 B',timeout=18000)
        send(a,'继续聊天')
        expect(b.locator('article p').last).to_have_text('继续聊天')
        # Suppress just the ACK, leaving both the socket and normal
        # broadcast alive. The five-second watchdog must retry safely.
        a.evaluate("""() => {
          const handle=socket.onmessage
          socket.onmessage=e=>{if(JSON.parse(e.data).type!=='ack')handle(e)}
        }""")
        send(a,'仅丢确认')
        expect(a.locator('#pending')).to_contain_text('等待确认')
        expect(a.locator('article.mine .receipt').last).to_be_visible()
        expect(a.locator('#pending')).to_contain_text('已接收',timeout=14000)
        expect(a.locator('article').last.locator('.receipt')).to_have_count(1)
        for page in [a,b]:
            expect(page.locator('article p').filter(has_text='仅丢确认')).to_have_count(1)
        print("PASS: ACK timeout on a healthy gateway, single echo on both pages")
        assert not errors, errors
        print('PASS: store outage, reconnect, epoch change, uncertain send paused, offline queue')
        browser.close()


if __name__ == '__main__':
    script = Path(__file__).with_name("fault_lab.sh")
    with Popen(["bash", str(script), sys.argv[1]], stdin=PIPE, stdout=PIPE) as lab:
        try:
            check(lab)
        finally:
            lab.stdin.close()
            lab.wait(timeout=10)
