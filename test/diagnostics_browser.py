"""Run the dashboard against simulated telemetry using local headless Chrome."""
from pathlib import Path
from tempfile import TemporaryDirectory
from html import escape
import os
import shutil
import subprocess

root = Path(__file__).resolve().parents[1]
html=root.joinpath("web/diagnostics.html").read_text(encoding="utf-8").replace("/* shared-tabs */",root.joinpath("web/tabs.css").read_text(encoding="utf-8"))
mock=r"""
let problem="";
window.onerror=msg=>{problem=String(msg);document.title=problem;};
const frame=i=>({
  version:"1.9.0",ms:i*2000+1000000,uptime:12573+2*i,sd:true,playing:true,status:"Playing",name:"So Far Away.flac",
  title:"So Far Away",artist:"Dire Straits",album:"Brothers in Arms",track:7,elapsed:2*i+5,duration:312,
  volume:15,steps:21,codec:"FLAC",bits:24,rate:96000,output:96000,bitrate:2799000,i2s:"Ready",mclk:true,
  cpu0:Math.round(26+9*Math.sin(i/12)+16*Math.sin(i/3)**8),cpu1:Math.round(49+13*Math.cos(i/13)+6*Math.sin(i/2)),
  ram:320,free:135+Math.round(3*Math.sin(i/12)),psram:8192,psFree:5194+Math.round(300*Math.sin(i/35)),
  minPs:2743,minFree:94,flash:16384,slot:5632,image:2600,fsUsed:1290,fs:4900,
  filled:900000+Math.round(38000*Math.sin(i/3))-Math.round(180000*Math.sin(i/15)**18),capacity:1048576,
  inBytes:i*705000+Math.round(40000*Math.sin(i/5)),outBytes:i*699000+Math.round(80000*Math.sin(i/3)),
  reads:i*28,readUs:i*110000,readBytes:i*705000,underruns:0,dma:i<80?0:1,dmaTime:12733,
  wifi:"Connected",rssi:-54,ip:"192.168.1.50",peer:"162.159.200.1",ntp:1789188123,server:"pool.ntp.org",
  card:"reading",spi:20,generation:3475887689,folders:42,attempts:1,limit:64,errors:0,
  cardSize:32000000000,total:31900000000,used:18300000000,cardEvent:"SD card inserted",
  seq:1,events:i===0?[[999000,"SD card inserted"]]:[],playlist:"Evening mix",stream:"https://example.org/music",attempt:1,result:"OK"
});
window.fetch=async()=>({ok:true,status:200,json:async()=>frame(150)});
"""
demo=r"""
try{
  historyMinutes=5;
  for(let i=0;i<150;i++)accept(frame(i),Date.now()-2000*(150-i));
  document.title="Desktop preview";
}catch(e){document.title=e.stack;}
"""
tests=r"""
setTimeout(async()=>{
 try{
   function assert(x,msg){if(!x)throw Error(msg);}
   assert(samples.length>=151&&charts.length===4,"samples");
   assert(previous.reserve>1&&previous.latency>0&&previous.input>0,"timing");
   assert(document.querySelectorAll(".entry").length>=2,"events");
   document.querySelector('[data-min="1"]').click();
   assert(historyRows().length<=31,"history");
   $("pause").click();assert(paused&&!controller,"pause");
   $("pause").click();await new Promise(r=>setTimeout(r,30));
   assert(!paused,"resume");$("pause").click();
   document.querySelector(".key button").click();
   document.querySelector("canvas").dispatchEvent(new KeyboardEvent("keydown",{key:"ArrowLeft"}));
   assert(!document.querySelector(".tooltip").hidden,"tooltip");
   let csv;URL.createObjectURL=b=>{csv=b;return ""};HTMLAnchorElement.prototype.click=()=>{};
   $("export").click();assert((await csv.text()).includes("reserve_s"),"CSV");
   $("exportLog").click();assert((await csv.text()).includes("DMA recovery"),"log CSV");
   $("clear").click();assert(!events.length,"clear");
   const idle={...frame(155),playing:false,sd:false,card:"absent",status:"Stopped",total:0,filled:undefined,capacity:undefined};
   accept(idle);assert(!previous.reserve&&$("sdUsage").hidden,"idle");
   const radio={...frame(156),sd:false,station:1,bitrate:128000,filled:12000};
   accept(radio);assert(interval===5&&previous.level==="critical","radio critical");
   accept({...frame(157),tail:true,filled:500});assert(!previous.level&&$("reserve").textContent==="Fully buffered","tail");
   assert(document.documentElement.scrollWidth<=innerWidth,"overflow "+document.documentElement.scrollWidth+" "+innerWidth);
   $("pause").click();suspend();window.fetch=async()=>({ok:false,status:403});await poll();
   assert(stopped&&!samples.length&&!events.length,"disabled");
   document.title=problem||"PASS "+innerWidth;
 }catch(e){document.title="FAIL "+e.message+" "+problem;}
},150);
"""

def main():
    chrome = (os.getenv("CHROME") or shutil.which("google-chrome") or
              shutil.which("chromium") or shutil.which("chrome") or
              r"C:\Program Files\Google\Chrome\Application\chrome.exe")
    src = html.replace("<script>", "<script>"+mock+"</script>\n<script>")
    start = "refreshCharts();renderLog();poll();"
    src = src.replace(start, start+demo+tests)
    src = src.replace("document.title=problem||", "parent.document.title=problem||")
    src = src.replace('document.title="FAIL', 'parent.document.title="FAIL')
    with TemporaryDirectory() as directory:
        tmp = Path(directory)
        page = tmp / "checks.html"
        for width in (320, 390, 768, 1280):
            page.write_text(
                '<!doctype html><meta charset=utf-8><title>Running</title>'
                f'<iframe width="{width}" height="4600" srcdoc="{escape(src)}"></iframe>',
                encoding="utf-8")
            result = subprocess.run([
                chrome, "--headless", "--disable-gpu", "--no-first-run",
                "--disable-background-networking", "--no-default-browser-check",
                "--disable-extensions", "--hide-scrollbars", "--virtual-time-budget=1250",
                "--user-data-dir="+str(tmp/"profile"), "--window-size=1400,1150",
                "--dump-dom", page.as_uri()
            ], capture_output=True, timeout=35, check=True,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            title = result.stdout.partition(b"<title>")[2].partition(b"</title>")[0].decode()
            if title != f"PASS {width}":
                raise SystemExit(f"Dashboard test at {width}px failed: {title}")
            print(title)


if __name__ == "__main__":
    main()
