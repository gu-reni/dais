"""Browser assertions for two peer.sh processes. SSH connects the test runner to A and A to B."""
import argparse
from contextlib import contextmanager
import secrets
import shlex
import subprocess
import sys

from playwright.sync_api import sync_playwright, expect


def check(a_lab, b_lab):
    def command(lab, action):
        lab.stdin.write((action+'\n').encode())
        lab.stdin.flush()
        return lab.stdout.readline().decode().strip()

    with sync_playwright() as w:
        browser = w.chromium.launch(channel='chrome', headless=True)

        def client(role, name):
            p = browser.new_page()
            p.set_default_timeout(15500)
            port = 18564 if role == 'A' else 18565
            p.goto(f'http://127.0.0.1:{port}/')
            p.fill('#nick', name)
            p.click('#join')
            expect(p.locator('#status')).to_contain_text('网关 '+role, timeout=14000)
            p.evaluate("""() => {
                window.initial=socket;window.framesSeen=[]
                socket.addEventListener('message', e=>framesSeen.push(JSON.parse(e.data)))
            }""")
            return p

        def post(p, text):
            p.fill('#text', text)
            p.press('#text', 'Enter')
            expect(p.locator('article p').last).to_have_text(text, timeout=14000)

        def choose(p, title):
            p.locator('.thread').filter(has_text=title).click()

        a = client('A', '林夏')
        b = client('B', '小戴')
        c = client('B', '海风')
        d = client('B', '阿辰')
        stats = command(b_lab, 'stats')
        assert stats == 'dais:notify:public,2,dais:notify:mail:A,1,dais:notify:mail:B,1', stats
        post(a, '公共频道联调')
        expect(d.locator('article p')).to_have_text('公共频道联调', timeout=10000)
        a.get_by_role('button', name='与小戴单聊').click()
        post(a, '来自 A 的私信')
        choose(b, '林夏')
        post(b, '来自 B 的回复')
        expect(a.locator('article p')).to_have_text(['来自 A 的私信', '来自 B 的回复'], timeout=11000)
        for p, origin, message in ((a, 'B', '来自 B 的回复'), (b, 'A', '来自 A 的私信')):
            p.locator('article').filter(has_text=message).locator('.traceLink').click()
            expect(p.locator('#origin')).to_have_text('网关 '+origin)
            expect(p.locator('#transport')).to_have_text('RPC → Redis')
            p.keyboard.press('Escape')
        print('PASS: two hosts, subscription counts 2/1/1, public and bidirectional private RPC', flush=True)
        a.click('#newGroup')
        a.fill('#groupTitle', '跨主机联调')
        for name in ['小戴', '海风']:
            a.locator('#choices label').filter(has_text=name).click()
        a.click('#doGroup')
        expect(a.locator('#roomName')).to_have_text('跨主机联调', timeout=13000)
        choose(b, '跨主机联调')
        choose(c, '跨主机联调')
        post(a, '三人组第一条')
        expect(c.locator('article p')).to_have_text('三人组第一条', timeout=10000)
        assert command(a_lab, 'stop-router') == 'done'
        a.fill('#text', '等待 A 恢复')
        a.press('#text', 'Enter')
        a.wait_for_function("framesSeen.some(m=>m.type==='busy'&&m.id===pending[0]?.id)")
        retry_id = a.evaluate('pending[0].id')
        post(b, 'B 继续群发')
        expect(a.locator('article p').last).to_have_text('B 继续群发', timeout=10000)
        assert command(a_lab, 'start-router') == 'done'
        a.wait_for_function(
            "id => pending.length === 0 && framesSeen.some(m => m.type === 'routed' && m.id === id)",
            arg=retry_id,
        )
        for p in [a, b, c]:
            expect(p.locator('article p')).to_have_text(
                ['三人组第一条', 'B 继续群发', '等待 A 恢复'], timeout=14000)
        assert not d.evaluate("framesSeen.some(m=>m.type==='mail')")
        for p in [a, b, c, d]:
            assert p.evaluate('socket===initial&&online')
        print('PASS: group order, A router down, B sending, A retry acknowledged with original ID, outsider isolation')
        browser.close()


SSH = ['ssh', '-T', '-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=yes',
       '-o', 'ConnectTimeout=8', '-o', 'ExitOnForwardFailure=yes',
       '-o', 'ServerAliveInterval=10', '-o', 'ServerAliveCountMax=3']


def forward(port):
    return ['-L', f'127.0.0.1:{port}:127.0.0.1:{port}']


@contextmanager
def peer(host, role, command, password):
    port = 18564 if role == 'A' else 18565
    args = [*SSH, *forward(port), '--', host, command]
    with subprocess.Popen(args, stdin = subprocess.PIPE, stdout = subprocess.PIPE) as proc:
        try:
            proc.stdin.write(password)
            proc.stdin.flush()
            if proc.stdout.readline().strip() != f'ready {role}'.encode():
                raise RuntimeError(f'Could not start lab {role}')
            yield proc
        finally:
            try:
                proc.communicate(input=b'quit\n', timeout=12)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.communicate()
                raise
            if proc.returncode and sys.exc_info()[0] is None:
                raise RuntimeError(f'Lab {role} exited with status {proc.returncode}')


def main():
    if not __debug__:
        raise RuntimeError('Run without -O so test assertions are enabled')
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--host-a', required=True, help='SSH alias reachable from this computer')
    cli.add_argument('--host-b', required=True, help='SSH alias reachable from host A')
    for role in ('A', 'B'):
        cli.add_argument('--cmd-' + role.lower(),
                         default=f'cd dais && timeout 160 bash tests/cluster/peer.sh {role} build',
                         help=f'Remote shell command starting peer.sh on {role}')
    args = cli.parse_args()
    password = secrets.token_hex(24).encode() + b'\n'
    nested = shlex.join([*SSH, *forward(18565), *forward(18566), '--', args.host_b, args.cmd_b])
    with peer(args.host_a, 'B', nested, password) as b:
        with peer(args.host_a, 'A', args.cmd_a, password) as a:
            check(a, b)


if __name__ == '__main__':
    main()
