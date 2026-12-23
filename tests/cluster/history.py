"""Run in a disposable lab only. See tests/cluster/README.md."""
import os
import sys
from pathlib import Path
from subprocess import Popen, PIPE
from tempfile import TemporaryDirectory

from playwright.sync_api import sync_playwright, expect

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from reconnect import join, send


def run(lab):
    assert lab.stdout.readline().strip()==b"ready"
    with sync_playwright() as w:
        b=w.chromium.launch(channel="chrome",headless=True)
        a=b.new_page()
        a.goto("http://127.0.0.1:18544/")
        join(a,"林夏")
        for i in range(18):
            send(a, f"第 {i+1} 条消息 · 验证重启后的顺序")
        expect(a.locator('#pending')).to_contain_text('已接收 18 条')
        lab.stdin.write(b"restart\n")
        lab.stdin.flush()
        assert lab.stdout.readline().strip()==b"restarted"
        reader=b.new_page(viewport={"width":390,"height":844})
        reader.goto("http://127.0.0.1:18545/")
        join(reader,"小戴")
        reader.click('#past')
        expect(reader.locator('#archive li')).to_have_count(16)
        expect(reader.locator('#archive li p').first).to_contain_text('第 18 条')
        reader.wait_for_timeout(1100)
        reader.click('#older')
        expect(reader.locator('#archive li')).to_have_count(18)
        texts=reader.locator('#archive li p').all_text_contents()
        assert texts==[f"第 {i} 条消息 · 验证重启后的顺序" for i in range(18,0,-1)]
        expect(reader.locator('#older')).to_be_hidden()
        for width in (390,1280):
            reader.set_viewport_size({"width":width,"height":840})
            assert reader.locator('#history').evaluate("e=>e.scrollWidth<=e.clientWidth")
            if os.getenv("DAIS_SCREENSHOTS"):
                reader.screenshot(path=Path(os.environ['DAIS_SCREENSHOTS'])/f"history-{width}.png")
        reader.keyboard.press("Escape")
        expect(reader.locator('article p')).to_have_count(0)
        send(reader,"后台重启后继续收发")
        expect(a.locator('article p').last).to_have_text("后台重启后继续收发",timeout=15000)
        b.close()
        print("PASS: AOF, reverse pagination, no live replay, mobile, reconnect")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: python3 tests/cluster/history.py ./build/gateway")
    gateway = Path(sys.argv[1]).resolve(strict=True)
    script = Path(__file__).resolve().with_name("history.sh")
    with TemporaryDirectory() as tmp, Popen(
        ["bash", str(script), str(gateway)], stdin=PIPE, stdout=PIPE,
        env=dict(os.environ, TMPDIR=tmp)
    ) as lab:
        try:
            run(lab)
        finally:
            lab.stdin.close()
            lab.wait(timeout=12)
        if lab.returncode:
            sys.exit(lab.returncode)
