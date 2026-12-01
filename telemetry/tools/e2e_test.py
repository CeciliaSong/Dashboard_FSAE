"""端到端联调：本地 wrangler dev + 回放日志的上传程序 + 无头浏览器。"""
import asyncio, subprocess, sys, time, json, urllib.request
from playwright.async_api import async_playwright
BASE='http://127.0.0.1:8787'
UP=['python3','pi/speeduck_uplink.py','--server',BASE,'--token','dev-car-token','--logdir','/tmp/sp/logs','--replay','tools/sample_fault.log','--speed','1','--config','/nonexistent']
def status(): return json.load(urllib.request.urlopen(BASE+'/api/status'))
async def main():
    async with async_playwright() as p:
        b=await p.chromium.launch(executable_path='/usr/bin/google-chrome',args=['--no-sandbox'])
        pg=await b.new_page(viewport={'width':1920,'height':1080}); errs=[]
        pg.on('pageerror',lambda e:errs.append(str(e)))
        await pg.goto(BASE+'/'); await pg.wait_for_timeout(1500)
        print('① 车未上线：',await pg.inner_text('#link-text'),'|',await pg.evaluate("state.offline_text"))
        await pg.screenshot(path='/tmp/sp/1-offline.png')
        up=subprocess.Popen(UP,stdout=open('/tmp/sp/uplink.log','w'),stderr=subprocess.STDOUT)
        await pg.wait_for_timeout(14000)
        s=await pg.evaluate("({alive:state.data_alive,speed:state.speed_kmh,soc:state.soc,cells:state.cell_v.length,temps:state.cell_t.length,ping:state.ping,rate:state.rx_rate,frames:live.frames.length,host:$('host-time').textContent,lat:$('latency').textContent,hz:state.report_hz})")
        print('② 车上线 14 秒后：',s); print('   服务器状态：',status())
        await pg.screenshot(path='/tmp/sp/2-live.png')
        # 改回报率：先无密钥
        await pg.evaluate("open('settings')"); await pg.wait_for_timeout(600)
        await pg.click('[data-hz="reportHz:5"]'); await pg.wait_for_timeout(800)
        print('③ 无密钥改回报率：',await pg.inner_text('#rate-msg'))
        await pg.fill('input[data-ctlkey]','dev-control-key'); await pg.keyboard.press('Tab'); await pg.wait_for_timeout(2500)
        await pg.evaluate("open('settings')"); await pg.wait_for_timeout(600)
        await pg.click('[data-hz="reportHz:5"]'); await pg.wait_for_timeout(1500)
        print('   有密钥改回报率：',await pg.inner_text('#rate-msg'),'| 车端日志：',[l.strip() for l in open('/tmp/sp/uplink.log') if '回报率' in l])
        n0=await pg.evaluate('live.frames.length'); await pg.wait_for_timeout(3000); n1=await pg.evaluate('live.frames.length')
        print('   3 秒内收到帧数：',n1-n0)
        await pg.screenshot(path='/tmp/sp/3-settings.png')
        # 日志上传与回放
        await pg.wait_for_timeout(9000)
        logs=json.load(urllib.request.urlopen(BASE+'/api/logs')); print('④ 服务器日志：',[(l['name'],l['size'],l['seconds'],l['frames']) for l in logs])
        await pg.evaluate("open('logs')"); await pg.wait_for_timeout(800)
        print('   列表：',(await pg.inner_text('#log-list')).replace('\n',' | ')[:200])
        await pg.screenshot(path='/tmp/sp/4-logs.png')
        btn=pg.locator('[data-replay^="/api/logs/"]').first
        await btn.click(); await pg.wait_for_timeout(2500)
        print('   回放：',await pg.inner_text('#log-msg'),'| 关键事件',await pg.evaluate("D.events.filter(e=>e.lv!=='info').length"))
        await pg.evaluate("open('');seek(D.events.find(e=>e.lv==='bad').i+5)"); await pg.wait_for_timeout(800)
        await pg.screenshot(path='/tmp/sp/5-replay.png'); await pg.click('#tp-exit'); await pg.wait_for_timeout(500)
        # 刷新页面：历史回填
        await pg.reload(); await pg.wait_for_timeout(2500)
        print('⑤ 刷新后回填帧数：',await pg.evaluate('live.frames.length'),'| 在线：',await pg.inner_text('#link-text'))
        # 车断开
        up.terminate(); up.wait(); await pg.wait_for_timeout(2500)
        print('⑥ 车断开后：',await pg.inner_text('#link-text'),'| 横幅：',(await pg.inner_text('#alarm-items')).replace('\n',' | ')[:120],'| 状态：',status()['car_online'])
        await pg.screenshot(path='/tmp/sp/6-carleft.png')
        print('页面错误：',errs); await b.close()
asyncio.run(main())
