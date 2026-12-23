"""Use only against a fresh local gateway and a separate Redis database."""
from pathlib import Path
from playwright.sync_api import sync_playwright, expect
import os

URL = os.getenv('DAIS_TEST_URL', 'http://127.0.0.1:18436/')
OUT = os.getenv('DAIS_SCREENSHOTS')


def page(browser, mobile=False, second=False):
    viewport = {'width': 390, 'height': 844} if mobile else {'width': 1280, 'height': 880}
    p = browser.new_page(viewport=viewport)
    p.set_default_timeout(4500)
    p.goto(os.getenv('DAIS_TEST_URL_B',URL) if second else URL)
    return p


def join(p, name, duplicate=False):
    p.fill('#nick', name)
    p.click('#join')
    if duplicate:
        expect(p.locator('#error')).to_contain_text('正在使用')
    else:
        expect(p.locator('#room')).to_be_visible()


def send(p, text):
    p.fill('#text', text)
    p.press('#text', 'Enter')
    expect(p.locator('article p').last).to_have_text(text)


def check(browser):
    alice, bob, other = page(browser), page(browser, second=True), page(browser, True)
    if OUT:
        alice.locator('#architecture summary').click()
        alice.screenshot(path=str(Path(OUT)/'architecture.png'), full_page=True)
    join(alice, '林夏')
    alice.click('#traceToggle')
    expect(alice.locator('#kind')).to_have_text('等待首条消息')
    join(bob, '小戴')
    if os.getenv('DAIS_TEST_URL_B'):
        assert alice.inner_text('#status').split('　')[0] != bob.inner_text('#status').split('　')[0]
    join(other, '小戴', duplicate=True)
    send(alice, '下午几点联调？')
    expect(bob.locator('article p')).to_have_text(['下午几点联调？'])
    expect(alice.locator('#kind')).to_have_text('实时 · 同网关')
    bob.click('.traceLink')
    if os.getenv('DAIS_TEST_URL_B'):
        expect(bob.locator('#kind')).to_have_text('实时 · 跨网关')
    bob.keyboard.press('Escape')
    expect(bob.locator('#trace')).to_be_hidden()
    bob.click('#exit')
    expect(alice.locator('#count')).to_contain_text('1')
    missed = ['时间定在下午三点。', '先试一下断线重连，再核对消息顺序。']
    for text in missed:
        send(alice, text)
    join(other, '小戴')
    send(other, '你好！')
    expect(other.locator('article p')).to_have_text(['你好！'])
    other.click('#exit')
    expect(alice.locator('#count')).to_contain_text('1')
    bob.reload()
    join(bob, '小戴')
    expect(bob.locator('article p')).to_have_text(missed + ['你好！'])
    expect(bob.locator('article small').first).to_contain_text('林夏')
    expect(bob.locator('article.mine')).to_have_count(0)
    expect(bob.locator('article small').last).to_contain_text('同名用户')
    bob.locator('.traceLink').first.click()
    expect(bob.locator('#kind')).to_contain_text('离线补收')
    seq = bob.inner_text('#sequence')
    send(bob, '收到，顺序和发送人都对。')
    expect(bob.locator('#sequence')).to_have_text(seq)
    bob.click('#follow')
    expect(bob.locator('#kind')).to_have_text('实时 · 同网关')
    send(alice, '好的，接下来试试手机端。')
    expect(bob.locator('article p')).to_have_count(5)
    expect(bob.locator('article.mine .receipt')).to_have_count(1)
    expect(bob.locator('#pending')).to_contain_text('服务端已接收 1 条')
    expect(bob.locator('#session')).to_contain_text('补收 3 条')
    if os.getenv('DAIS_TEST_URL_B'):
        expect(bob.locator('#kind')).to_have_text('实时 · 跨网关')
        expect(bob.locator('#session')).to_contain_text('跨网关 4 条')
    for name, width, height in [('Dais', 1280, 880), ('Dais-mobile', 390, 844)]:
        bob.set_viewport_size({'width': width, 'height': height})
        assert bob.evaluate('document.documentElement.scrollWidth <= innerWidth')
        if OUT:
            bob.screenshot(path=str(Path(OUT) / (name + '.png')), full_page=True)
    bob.click('#exit')
    expect(alice.locator('#count')).to_contain_text('1')
    join(bob, '小戴')
    send(alice, '测试新消息')
    expect(bob.locator('article p')).to_have_text(['测试新消息'])
    expect(bob.locator('#session')).to_contain_text('共 1 条')
    bob.click('#exit')
    expect(alice.locator('#count')).to_contain_text('1')
    for i in range(18):
        send(alice, str(i))
    join(bob, '小戴')
    expect(bob.locator('article p')).to_have_text([str(i) for i in range(2, 18)])
    print('PASS: nickname conflict, live, offline, sender, browser isolation, order, no replay, 16 cap, responsive')


if __name__ == '__main__':
    with sync_playwright() as w:
        browser = w.chromium.launch(channel=os.getenv('DAIS_BROWSER', 'chrome'), headless=True)
        try:
            check(browser)
        finally:
            browser.close()
