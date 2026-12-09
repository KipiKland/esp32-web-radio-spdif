function createDiagnosticsPoll(output, enabled){
  let timer;
  let loading=false;
  const active=()=>enabled()&&!document.hidden;
  async function refresh(){
    clearTimeout(timer);
    if(!active()||loading)return;
    loading=true;
    try{
      const response=await fetch("/api/diagnostics/metrics",{
        cache:"no-store",signal:AbortSignal.timeout(3000)
      });
      if(!response.ok)throw new Error("Diagnostics unavailable");
      const text=await response.text();
      if(active())output.textContent=text;
    }catch(error){
      if(active())output.textContent=error.message;
    }finally{
      loading=false;
      if(active())timer=setTimeout(refresh,2000);
    }
  }
  document.addEventListener("visibilitychange",refresh);
  return refresh;
}
