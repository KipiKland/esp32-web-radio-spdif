(()=>{
  const clock=document.querySelector(".radio-clock");
  const date=clock.querySelector("span"),time=clock.querySelector("strong");
  let base=0,start=0,tick,retry,version=0;
  function draw(){
    // UTC arithmetic keeps the wall time independent of the browser timezone.
    const iso=new Date(base+performance.now()-start).toISOString();
    date.textContent=iso.slice(0,10).split("-").reverse().join(".");
    time.textContent=iso.slice(11,19);
    clock.dateTime=iso.slice(0,19);
  }
  async function refresh(){
    const request=++version;
    clearTimeout(retry);
    clearInterval(tick);
    if(document.hidden)return;
    let delay=10000;
    try{
      const response=await fetch("/api/clock",{cache:"no-store",signal:AbortSignal.timeout(5000)});
      const stamp=await response.text();
      if(request!==version)return;
      if(!response.ok||!stamp)throw new Error();
      base=Date.parse(stamp+"Z");
      if(!Number.isFinite(base))throw new Error();
      start=performance.now();
      draw();
      tick=setInterval(draw,1000);
      delay=60000;
    }catch{
      if(request!==version)return;
      clock.removeAttribute("datetime");
      date.textContent="Radio time";
      time.textContent="--:--:--";
    }
    retry=setTimeout(refresh,delay);
  }
  document.addEventListener("visibilitychange",refresh);
  window.addEventListener("radio-time-change",refresh);
  refresh();
})();
