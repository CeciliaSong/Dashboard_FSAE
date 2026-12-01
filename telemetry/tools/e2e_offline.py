import asyncio, subprocess
from playwright.async_api import async_playwright
BASE='http://127.0.0.1:8787'
UP=['python3','pi/speeduck_uplink.py','--server',BASE,'--token','dev-car-token','--logdir','/tmp/sp/logs','--replay','tools/sample_fault.log','--config','/nonexistent']
async def main():
    async with async_playwright() as p:
        b=await p.chromium.launch(executable_path='/usr/bin/google-chrome',args=['--no-sandbox'])
        pg=await b.new_page(viewport={'width':1920,'height':1080}); errs=[]; pg.on('pageerror',lambda e:errs.append(str(e)))
        await pg.goto(BASE+'/'); up=subprocess.Popen(UP,stdout=open('/tmp/sp/uplink2.log','w'),stderr=subprocess.STDOUT)
        await pg.wait_for_timeout(8000); print('上线：',await pg.inner_text('#link-text'),await pg.inner_text('#latency'))
        await pg.screenshot(path='/tmp/sp/2-live.png')
        up.terminate(); up.wait(); await pg.wait_for_timeout(1500)
        print('断开 1.5 秒后：',await pg.inner_text('#link-text'),'| 事件：',await pg.evaluate("live.events.slice(-1).map(e=>e.text)"),'| 横幅：',await pg.evaluate("$('alarm').className"))
        await pg.screenshot(path='/tmp/sp/6-carleft.png')
        up=subprocess.Popen(UP,stdout=open('/tmp/sp/uplink3.log','w'),stderr=subprocess.STDOUT); await pg.wait_for_timeout(5000)
        print('重新上线：',await pg.inner_text('#link-text'),'| 事件：',await pg.evaluate("live.events.slice(-2).map(e=>e.text)"))
        up.terminate(); up.wait(); print('页面错误：',errs); await b.close()
asyncio.run(main())
