import asyncio, subprocess
from playwright.async_api import async_playwright
BASE='http://127.0.0.1:8787'
UP=['python3','pi/speeduck_uplink.py','--server',BASE,'--token','dev-car-token','--logdir','/tmp/sp2','--replay','tools/sample_fault.log','--config','/nonexistent']
async def main():
    async with async_playwright() as p:
        b=await p.chromium.launch(executable_path='/usr/bin/google-chrome',args=['--no-sandbox'])
        pg=await b.new_page(viewport={'width':1920,'height':1080}); errs=[]; pg.on('pageerror',lambda e:errs.append(str(e)))
        await pg.goto(BASE+'/'); up=subprocess.Popen(UP,stdout=open('/tmp/sp/uplink4.log','w'),stderr=subprocess.STDOUT)
        await pg.wait_for_timeout(9000)
        print('实时主页面：',await pg.evaluate("[...document.querySelectorAll('#health-readings .health-reading')].map(e=>e.dataset.metric+'='+e.querySelector('.num').textContent+'/'+e.querySelector('.tag').textContent).join('  ')"))
        print('实时帧里：扭矩请求',await pg.evaluate('state.torque_request_permil'),'| 最低单体 mV',await pg.evaluate('state.cell_v_min'),'| 链路',await pg.inner_text('#link-text'),await pg.inner_text('#latency'))
        await pg.click('#lap-toggle'); await pg.wait_for_timeout(3000); await pg.keyboard.press('KeyL'); await pg.wait_for_timeout(500)
        print('实时计圈：',(await pg.inner_text('#lap-overview-list')).replace('\n',' '),'|',(await pg.inner_text('#lap-recent')).replace('\n',' '))
        await pg.screenshot(path='/tmp/sp/live-main.png')
        up.terminate(); up.wait(); await pg.wait_for_timeout(1500); print('断开后：',await pg.inner_text('#link-text'))
        print('页面错误：',errs); await b.close()
asyncio.run(main())
