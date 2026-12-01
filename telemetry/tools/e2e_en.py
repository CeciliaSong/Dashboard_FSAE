import asyncio, subprocess
from playwright.async_api import async_playwright
BASE='http://127.0.0.1:8787'
UP=['python3','pi/speeduck_uplink.py','--server',BASE,'--token','dev-car-token','--logdir','/tmp/sp/logs','--replay','tools/sample_fault.log','--config','/nonexistent']
LEFT="""(()=>{const out=new Set(),w=document.createTreeWalker($('stage'),NodeFilter.SHOW_TEXT);let n;
 while((n=w.nextNode())){const el=n.parentElement;if(el.closest('[data-notr]'))continue;const cs=getComputedStyle(el);if(cs.display==='none'||cs.visibility==='hidden'||el.closest('.dup'))continue;
  if(/[\\u3000-\\u303f\\u4e00-\\u9fff\\uff00-\\uffef]/.test(n.nodeValue))out.add(n.nodeValue.trim());}return [...out];})()"""
async def main():
    async with async_playwright() as p:
        b=await p.chromium.launch(executable_path='/usr/bin/google-chrome',args=['--no-sandbox'])
        pg=await b.new_page(viewport={'width':1920,'height':1080}); errs=[]; pg.on('pageerror',lambda e:errs.append(str(e)))
        await pg.goto(BASE+'/'); await pg.evaluate("localStorage.setItem('speeduck-telemetry-cfg',JSON.stringify({lang:'en'}))"); await pg.reload(); await pg.wait_for_timeout(1500)
        left=set(await pg.evaluate(LEFT))
        up=subprocess.Popen(UP,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL); await pg.wait_for_timeout(6000)
        for v in ["open('settings')","open('logs')","open('metric','tbatt')",""]:
            if v: await pg.evaluate(v)
            await pg.wait_for_timeout(700); left|=set(await pg.evaluate(LEFT))
        await pg.evaluate("open('settings')"); await pg.wait_for_timeout(600); await pg.click('[data-hz="reportHz:2"]'); await pg.wait_for_timeout(600)
        left|=set(await pg.evaluate(LEFT)); print('rate msg:',await pg.inner_text('#rate-msg'))
        await pg.screenshot(path='/tmp/sp/en-settings.png')
        up.terminate(); up.wait(); await pg.wait_for_timeout(1500); await pg.evaluate("open('')"); await pg.wait_for_timeout(700); left|=set(await pg.evaluate(LEFT))
        print('link:',await pg.inner_text('#link-text')); print('残留中文:',sorted(left)); print('ERR',errs)
        await pg.evaluate("localStorage.removeItem('speeduck-telemetry-cfg');localStorage.removeItem('speeduck-control-key')"); await b.close()
asyncio.run(main())
