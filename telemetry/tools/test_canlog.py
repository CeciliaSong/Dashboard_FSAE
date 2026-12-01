"""不接硬件测试记录程序：用假 socket 按内核 can_frame 结构喂帧。"""
import json, os, struct, sys, threading, time, gzip, signal
sys.path.insert(0, 'pi')
import cancore, speeduck_canlog as cl
frames = list(cancore.iter_candump('tools/sample_fault.log'))[:6000]
class FakeSock:
    def __init__(s): s.i = 0
    def settimeout(s, t): pass
    def close(s): pass
    def recv(s, n):
        if s.i >= len(frames): time.sleep(0.05); raise __import__('socket').timeout()
        ts, cid, data, ext = frames[s.i]; s.i += 1
        flag = 0x80000000 if ext else 0
        return struct.pack('=IB3x8s', cid | flag, len(data), data.ljust(8, b'\0'))
cl.open_can = lambda ch: FakeSock()
cl.ROTATE_S = 2          # 测试时 2 秒换一个文件
root = '/tmp/cl_test'; os.system(f'rm -rf {root}')
sys.argv = ['x', '--dir', root]
threading.Timer(5.5, lambda: os.kill(os.getpid(), signal.SIGINT)).start()
cl.main()
out = sorted(os.listdir(root + '/outbox')); print('outbox:', out)
n = 0; first = None
for f in out:
    if f.endswith('.gz'):
        with gzip.open(f'{root}/outbox/{f}', 'rt') as g:
            lines = g.read().splitlines(); n += len(lines); first = first or lines[0]
print('总行数', n, '应为', len(frames), '| 第一行', first)
print('current.json:', open(root + '/current.json').read())
# 和原始日志逐帧比对 ID 与数据
got = []
for f in out:
    if f.endswith('.gz'): got += [(c, d) for _, c, d, _ in cancore.iter_candump(f'{root}/outbox/{f}')]
print('ID 与数据完全一致：', got == [(c, d) for _, c, d, _ in frames])
