"""Exercise the player controls while a station starts, times out and retries."""
from pathlib import Path
from tempfile import TemporaryDirectory
import os
import shutil
import subprocess


def main():
    root = Path(__file__).resolve().parents[1]
    html = (root / "web/player.html").read_text(encoding="utf-8")
    checks = r"""
try {
  const check=(ok,name)=>{if(!ok)throw Error(name);};
  stations=[{id:1,name:"Slow radio",hasIcon:true,iconVersion:7},{id:2,name:"Other radio"}];
  const state={stationId:1,stationIconVersion:7,stationName:"Slow radio",status:"Connecting to radio",
    stopped:false,playing:false,canStartPlayback:false,volume:10,volumeMax:21};
  playerState={...state,deferArtwork:true};
  renderStations();
  check(!document.querySelector("#currentArt img"),"defer artwork");
  applyPlayerState(state);
  check(document.querySelector("#currentArt img"),"resume artwork");
  check(playButton.disabled&&!stopButton.disabled,"connecting controls");
  check(!stationList.lastElementChild.disabled,"switch disabled");
  applyPlayerState({...state,stopped:true,stationUnavailable:true,
    status:"Station unavailable",canStartPlayback:true});
  check(document.querySelector("#playStatus").textContent==="Station unavailable","status");
  check(document.querySelector("#stationName").textContent==="Slow radio","station");
  check(!playButton.disabled&&stopButton.disabled,"retry controls");
  let command;
  sendControl=value=>{command=value;};
  playButton.click();
  check(command.action==="play","retry");
  applyPlayerState(state);
  stationList.lastElementChild.click();
  check(command.action==="select"&&command.id===2,"switch");
  stopButton.click();
  check(command.action==="stop","cancel");
  applyPlayerState({...state,stopped:true,status:"Playback stopped",canStartPlayback:true});
  check(!stationList.querySelector(".selected"),"stop clears selection");
  document.title="PASS";
} catch(error) { document.title="FAIL "+error.message; }
"""
    html = html.replace("updateView();\nrefreshPlayer();", checks)
    chrome = (os.getenv("CHROME") or shutil.which("google-chrome") or
              shutil.which("chromium") or shutil.which("chrome") or
              r"C:\Program Files\Google\Chrome\Application\chrome.exe")
    with TemporaryDirectory() as directory:
        page = Path(directory) / "radio.html"
        page.write_text(html, encoding="utf-8")
        result = subprocess.run([
            chrome, "--headless", "--disable-gpu", "--no-first-run",
            "--disable-background-networking", "--disable-extensions",
            "--user-data-dir=" + str(page.parent / "profile"), "--dump-dom", page.as_uri()
        ], capture_output=True, timeout=35, check=True,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        title = result.stdout.partition(b"<title>")[2].partition(b"</title>")[0].decode()
        if title != "PASS":
            raise SystemExit("Radio controls test failed: " + title)
        print("Radio controls passed")


if __name__ == "__main__":
    main()
