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
  largestFree:32768,dmaFree:49152,stackFree:{main:2048,audio:4096,sd:1536,update:768},
  minPs:2743,minFree:94,flash:16384,slot:5632,image:2600,fsUsed:1290,fs:4900,
  filled:900000+Math.round(38000*Math.sin(i/3))-Math.round(180000*Math.sin(i/15)**18),capacity:1048576,
  inBytes:i*705000+Math.round(40000*Math.sin(i/5)),outBytes:i*699000+Math.round(80000*Math.sin(i/3)),
  reads:i*28,readUs:i*110000,readBytes:i*705000,underruns:0,dma:i<80?0:1,dmaTime:12733,
  wifi:"Connected",rssi:-54,ip:"192.168.1.50",peer:"162.159.200.1",ntpActive:true,ntp:1789188123,server:"pool.ntp.org (162.159.200.1)",
  reset:"Software restart",channel:6,sleepOff:true,wifiAttempts:2,wifiDrops:1,wifiReason:201,idleReleases:3,maxHandlerMs:123,maxGapMs:34,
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
   assert(samples.length>=151&&charts.length===6,"samples");
   assert($("ramInfo").textContent.includes("32.00 KiB")&&$("ramInfo").textContent.includes("48.00 KiB"),"internal heap");
   assert(!$("stackPanel").hidden&&$("stackInfo").textContent.includes("0.75 KiB"),"stack minima");
   $("stackPanel").open=true;
   resources({...previous,stackFree:{main:512}});
   assert($("stackInfo").textContent.includes("0.50 KiB")&&!$("stackInfo").textContent.includes("undefined"),"missing workers");
   assert($("stackPanel").open&&$("stackInfo").querySelectorAll("dd")[3].textContent===dash,"unused updater");
   resources({...previous,stackFree:{main:512,update:0}});
   assert($("stackInfo").querySelectorAll("dd")[3].textContent==="0.00 KiB","zero stack margin");
   assert(previous.reserve>1&&previous.latency>0&&previous.input>0,"timing");
   assert($("network").textContent.split(previous.peer).length===2&&$("network").textContent.includes("pool.ntp.org"),"NTP hostname");
   resources({...previous,wifi:"Setup hotspot",ntpActive:false,ntp:undefined});
   assert($("network").textContent.includes("Waiting for Wi-Fi"),"setup hotspot should not sync");
   resources({...previous,ntpActive:false,wifi:"Disconnected"});
   assert($("network").textContent.includes("Waiting for Wi-Fi")&&$("network").textContent.includes(previous.peer),"offline retains last sync");
   resources({...previous,ntp:undefined});
   assert($("network").textContent.includes("Waiting for sync"),"connected before first sync");
   resources({...previous,server:previous.peer});
   assert($("network").textContent.split(previous.peer).length===2,"IP-only NTP");
   assert($("cardInfo").textContent.includes("32.00 GB")&&$("capacity").textContent.includes("18.30 GB used")&&$("capacity").textContent.includes("13.60 GB free"),"decimal SD units");
   const bytesPerSecond=(frame(150).outBytes-frame(149).outBytes)/2;
   assert(previous.consumption===bytesPerSecond/125&&Math.abs(previous.reserve-previous.filled/bytesPerSecond)<1e-9,"kbps and reserve");
   assert(document.querySelectorAll(".entry").length>=2,"events");
   const network=$("network").textContent;
   assert(["Software restart","Modem sleepOff","Last disconnect code201","123 ms","34 ms"].every(v=>network.includes(v)),"network diagnostics");
   document.querySelector('[data-min="1"]').click();
   assert(historyRows().length<=31,"history");
   $("pause").click();assert(paused&&!controller,"pause");
   $("pause").click();await new Promise(r=>setTimeout(r,30));
   assert(!paused,"resume");$("pause").click();
   document.querySelector(".key button").click();
   document.querySelector("canvas").dispatchEvent(new KeyboardEvent("keydown",{key:"ArrowLeft"}));
   assert(!document.querySelector(".tooltip").hidden,"tooltip");
   let csv;URL.createObjectURL=b=>{csv=b;return ""};HTMLAnchorElement.prototype.click=()=>{};
   $("export").click();assert((await csv.text()).includes('"input_kbps","consumed_kbps","sd_KiB_s"'),"CSV");
   $("exportLog").click();assert((await csv.text()).includes("DMA recovery"),"log CSV");
   $("clear").click();assert(!events.length,"clear");
   const idle={...frame(155),playing:false,sd:false,card:"absent",status:"Stopped",total:0,filled:undefined,capacity:undefined};
   accept(idle);assert(!previous.reserve&&$("sdUsage").hidden,"idle");
   const radio={...frame(156),sd:false,station:1,bitrate:128000,filled:12000};
   const measured=derive({...radio,filled:18432,block:18000,bitrate:192000,bytesPerSec:24000,pressure:3},null,Date.now());
   assert(measured.reserve===0.018&&measured.level==="critical","decoder margin");
   const local=derive({...frame(157),filled:388096,block:4096,bytesPerSec:768000,pressure:0},null,Date.now());
   assert(local.reserve===0.5&&local.level==="normal","ALAC ring consumption");
   accept(radio);assert(interval===5&&previous.level==="critical","radio critical");
   accept({...frame(157),tail:true,filled:500});assert(!previous.level&&$("reserve").textContent==="Fully buffered","tail");
   assert(document.documentElement.scrollWidth<=innerWidth,"overflow "+document.documentElement.scrollWidth+" "+innerWidth);
   const row=i=>[frame(i).ms,7,3,2*i,0,500000,1000000,i*65536,i*32768,
     i*10,i*50000,i*65536,0,0,128,4096,30,40,-56,96000,24,96000,0,1,"FLAC","reading"];
   const extended=decodeHistory([...row(10),4096,768000,50,22,30,4,250,1500,25,14000,1500,1,262144],frame(20));
   assert(extended.block===4096&&extended.dmaMs===30&&extended.peakReadUs===14000&&extended.prefill===262144,"history telemetry");
   const page=(end,n,session=42)=>({session,start:end-n,oldest:Math.max(0,end-452),
     history:Array.from({length:n},(_,i)=>row(end-n+i))});
   accept({...frame(500),...page(501,3)});
   const req=controller=new AbortController();
   window.fetch=async url=>{
     const before=Number(url.split("=")[1]);
     return {ok:true,json:async()=>({...page(before,Math.min(32,before-49)),oldest:49})};
   };
   await loadHistory({...previous,level:"critical"},req);
   assert(historyCache.size===35&&!$("notice").hidden,"critical backfill limit");
   await loadHistory(previous,req);
   for(const minutes of [1,5,15]){
     historyMinutes=minutes;
     const rows=historyRows();
     assert(rows.length===minutes*30+1,"window "+minutes+" got "+rows.length);
     assert(rows[0].consumption===131.072&&rows[0].latency===5,"rate baseline");
   }
   accept({...frame(520),...page(521,3)});
   await loadHistory(previous,req);
   assert(samples.length===451&&samples[0].ms===frame(70).ms,"resume and expire");
   accept({...frame(521),...page(1,1,43),history:[row(521)]});
   assert(samples.length===1&&historyCache.size===1,"new session");
   const wrapped=[row(521),row(522)];
   wrapped[0][0]=(-1000)>>>0;wrapped[1][0]=1000;
   accept({...frame(522),ms:1000,...page(2,2,43),history:wrapped});
   assert(samples.length===2&&samples[1].consumption===131.072,"millis rollover");
   const originalTimeout=window.setTimeout;
   window.setTimeout=(fn,ms)=>originalTimeout(fn,ms===5000?0:ms);
   window.fetch=async url=>({ok:true,json:async()=>url.endsWith("?sample=42")
     ?{elapsedUs:5000000,tasks:[["worker",-1,50000],["IDLE0",0,3000000]],omitted:1,
       board:"H705 AMOLED",loop:[["drawClock()",5,1000,300],["display.present()",5000,1250000,50000]]}
     :{sample:42}});
   await $("measureTasks").onclick();
   const report=$("taskResults").textContent;
   const timings=$("loopResults").textContent;
   assert(timings.includes("H705 AMOLED")&&timings.includes("25.00%")&&timings.includes("250.00")&&timings.indexOf("display.present")<timings.indexOf("drawClock"),"loop timings");
   assert(report.includes("60.00%")&&report.includes("Any")&&report.indexOf("IDLE0")<report.indexOf("worker"),"task report");
   window.fetch=async()=>({ok:false,json:async()=>({error:"Busy"})});
   await $("measureTasks").onclick();
   assert(!$("measureTasks").disabled&&!$("taskResults").textContent&&$("taskStatus").textContent==="Busy","task refusal");
   window.setTimeout=originalTimeout;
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
    src = html.replace("<script>", "<script>"+mock+"</script>\n<script>", 1)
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
