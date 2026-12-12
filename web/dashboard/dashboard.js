"use strict";
const $=id=>document.getElementById(id);
const esc=v=>String(v??"").replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"})[c]);
const text=(id,v)=>$(id).textContent=v;
function formatBytes(value) {
  if (typeof value !== "number" && (typeof value !== "string" || !value.trim())) return "—";
  let size = Number(value);
  if (!Number.isFinite(size) || size < 0) return "—";
  const units = ["B", "KB", "MB", "GB", "TB", "PB"];
  let unit = 0;
  while (unit < units.length - 1 && size >= 999.995) {
    size /= 1000;
    unit++;
  }
  return Number(size.toFixed(2)) + " " + units[unit];
}
const formData=f=>Object.fromEntries(new FormData(f));
const state={devices:[],plans:[],records:[],runs:[],targets:[],channels:new Map()};
const rows=(id,html,cols)=>$(id).innerHTML=html||'<tr><td colspan="'+cols+'" class="muted">暂无数据</td></tr>';
const statusText={idle:"未运行",queued:"已排队",running:"执行中",success:"成功",failed:"失败",partial:"部分成功",interrupted:"已中断"};
const button=(action,label,id)=>'<button type="button" data-action="'+action+'" data-id="'+esc(id)+'">'+label+'</button>';
const input=(f,key)=>f.elements.namedItem(key);
let toastTimer, imageUrl, detailDevice, recordingChannels=[], recordingChannelRequest=0, recordingView=null, snapshotView=null;
const base=location.pathname.startsWith("/nvr/")?"/nvr":"";

function toast(msg,bad=false){
  const e=$("toast");e.textContent=msg;e.classList.toggle("bad",bad);e.hidden=false;
  clearTimeout(toastTimer);toastTimer=setTimeout(()=>e.hidden=true,bad?6500:3400);
}
async function api(path,{method="GET",body,binary=false,raw=false,signal}={}){
  const r=await fetch(base+"/manage/"+path,{method,cache:"no-store",signal,
    headers:body===undefined?{}:{"Content-Type":"application/json"},
    body:body===undefined?undefined:JSON.stringify(body)});
  if(!r.ok){
    const j=await r.json().catch(()=>({}));
    throw new Error(j.error?.message||j.msg||"HTTP "+r.status);
  }
  if(raw)return r;
  return binary?await r.blob():await r.json();
}
function showTab(key){
  const downloads=key==="downloads";
  if(downloads||location.hash==="#downloads")history.replaceState(null,"",location.pathname+location.search+(downloads?"#downloads":""));
  document.querySelectorAll("[data-panel]").forEach(p=>p.hidden=p.dataset.panel!==key);
  document.querySelectorAll("[data-tab]").forEach(p=>{
    if(p.dataset.tab===key)p.setAttribute("aria-current","page");else p.removeAttribute("aria-current");
  });
  window.dashboardDownloads?.setActive(downloads,formatBytes);
}
function badge(status,label){
  const type=status==="success"?" ok":status==="failed"||status==="partial"?" bad":"";
  return '<span class="badge'+type+'">'+esc(label||statusText[status]||status)+'</span>';
}
function liveLabel(p){
  const extras=[p.daily_start&&p.daily_end?p.daily_start+"–"+p.daily_end:"",p.start_date||p.end_date?(p.start_date||"不限")+" 至 "+(p.end_date||"不限"):""].filter(Boolean);
  return (p.kind==="daily"?(p.times||[]).join(" / "):"每 "+(p.interval_seconds||300)+" 秒")+(extras.length?" · "+extras.join(" · "):"");
}
function historyLabel(p){
  return p.history_kind==="times"?(p.history_times||[]).length+" 个回放时间点":
    (p.history_start||"")+" 至 "+(p.history_end||"")+"，每 "+(p.history_interval_seconds||60)+" 秒";
}
const supportedDevice=d=>Boolean(d)&&d.supported!==false&&(d.brand===undefined||d.brand==="hikvision");
const availableDevices=()=>state.devices.filter(supportedDevice);
function render(){
  text("count-devices",availableDevices().length);text("count-plans",state.plans.filter(p=>p.enabled&&p.supported!==false).length);
  text("count-success",state.records.filter(r=>r.status==="success").length);
  rows("devices",state.devices.map(d=>{
    const supported=supportedDevice(d);
    const category=d.device_type&&d.device_type!=="unknown"?d.device_type.toUpperCase():"";
    return '<tr><td>'+esc(d.name)+(supported?'<br><small>'+esc([category,d.model].filter(Boolean).join(" · "))+'</small>':'<br><small>非海康设备 · 不可使用</small>')+
      '</td><td>'+esc(d.host)+':'+esc(d.port)+'</td><td>'+
      (supported?button("device-detail","设备详情",d.id)+button("device-edit","编辑",d.id):"")+
      button("device-delete","删除",d.id)+'</td></tr>';
  }).join(""),3);
  const recorder=$("recording-device"), previous=recorder.value;
  recorder.innerHTML=deviceOptions(previous);
  if(previous&&!recorder.value)loadRecordingChannels();
  const planRow=p=>{
    const names=p.targets.map(t=>(state.devices.find(d=>d.id===t.device_id)?.name||t.device_id)+" / "+
      (t.channels==="all"?"全通道":t.channels.join(","))).join("；");
    return '<tr><td>'+esc(p.name)+'<br><small>'+esc(names)+'</small></td><td>'+
      esc(p.mode==="history"?"回放 · "+historyLabel(p):"实时 · "+liveLabel(p))+
      '<br><small>'+(p.media_type==="video"?"每段 "+esc(p.duration_seconds)+" 秒 · ":"")+(p.upload?"本地 + OSS":"本地")+'</small></td><td>'+
      badge(p.status,p.supported===false?"需更换为海康设备":p.enabled||["queued","running"].includes(p.status)?null:"停用")+'<br><small>'+esc(p.last_run||"")+
      (p.run?" · 成功 "+esc(p.run.success)+" / 失败 "+esc(p.run.failed):p.last_run?" · 成功 "+esc(p.last_success||0)+" / 失败 "+esc(p.last_failed||0):"")+
      (p.last_error?"<br>"+esc(p.last_error):"")+'</small></td><td>'+(p.supported===false?"":button("plan-run","立即运行",p.id))+button("plan-edit","编辑",p.id)+
      button("plan-delete","删除",p.id)+'</td></tr>';
  };
  rows("plans",state.plans.filter(p=>p.media_type!=="video").map(planRow).join(""),4);
  rows("video-plans",state.plans.filter(p=>p.media_type==="video").map(planRow).join(""),4);
  rows("runs",state.runs.map(r=>'<tr><td>'+esc(r.name)+'<br><small>'+
    esc((r.media_type==="video"?"视频":"截图")+(r.mode==="history"?" / 录像回放":" / 实时"))+
    '</small></td><td>'+esc(r.started_at||r.created_at)+'<br><small>'+esc(r.finished_at||"")+
    '</small></td><td>'+badge(r.status)+'<br><small>'+esc(r.error||"")+
    '</small></td><td>成功 '+esc(r.success)+' / 失败 '+esc(r.failed)+'</td></tr>').join(""),4);
  rows("records",state.records.map(r=>'<tr><td>'+esc(r.plan)+'<br><small>'+esc(r.camera)+' / 通道 '+esc(r.channel)+
    '</small></td><td>'+esc(r.time)+(r.target?'<br><small>目标 '+esc(r.target)+'<br>OSD '+esc(r.osd||"未命中")+'</small>':"")+
    '</td><td>'+badge(r.status)+'<br><small>'+esc(r.error||((r.duration_ms||0)+" ms / "+formatBytes(r.bytes??0)))+
    '</small></td><td>'+(r.has_image?button("record-image","预览",r.id):r.has_video?button("record-video","下载 MP4",r.id):"")+'<br><small>'+esc(r.object_key||"")+'</small></td></tr>').join(""),4);
}
async function reload(storage=false){
  const [devices,plans,records,runs]=await Promise.all(["devices","plans","records","runs"].map(path=>api(path)));
  Object.assign(state,{devices,plans,records,runs});render();
  text("connection","服务在线");$("connection").className="badge ok";
  if(storage) {
    const j=await api("storage"), f=$("storage-form");
    for(const k of ["endpoint","bucket","region","prefix","access_key_id"])input(f,k).value=j[k]||"";
    input(f,"force_path_style").checked=!!j.force_path_style;
    text("storage-status",j.has_secret?"已保存 Secret":"未配置 Secret");
  }
}
const statusLabel=c=>({online:"在线",offline:"离线",connecting:"连接中",disabled:"未启用",
  unconfigured:"未配置",unknown:"状态未知"}[c.status]||(c.online?"在线":c.configured?"状态未知":"未配置"));
const selectable=channels=>channels.filter(c=>c.configured!==false);
const channelCells=c=>"<td>"+esc(c.channel)+"</td><td>"+esc(c.name)+"</td><td>"+esc(statusLabel(c))+"</td>";
const deviceOptions=(id,own="")=>'<option value=""'+(id?"":" selected")+'>请选择 NVR</option>'+
  availableDevices().map(d=>'<option value="'+esc(d.id)+'"'+(id===d.id?" selected":"")+
    (own&&state.targets.some(t=>t!==own&&t.device_id===d.id)?" disabled":"")+'>'+
    esc(d.name+" · "+d.host+":"+d.port)+'</option>').join("");
function deviceSummary(info){
  const kind=info.device_type&&info.device_type!=="unknown"?info.device_type.toUpperCase():"类型未知";
  const model=info.model||(info.device_type_code?"型号代码 "+info.device_type_code:"");
  return [info.name+(info.name_source==="address"?"（设备未返回名称）":""),kind,model].filter(Boolean).join(" · ");
}
async function detailChannels(){
  const id=detailDevice.id;
  text("detail-channel-status","正在读取设备…");
  try{
    const info=await api("devices/"+id+"/info");
    if(detailDevice?.id!==id)return;
    const channels=info.channels||[];
    text("detail-title",info.name);
    text("detail-address",detailDevice.host+":"+detailDevice.port+" · "+deviceSummary(info));
    rows("detail-channels",channels.map(c=>"<tr>"+channelCells(c)+"</tr>").join(""),3);
    text("detail-channel-status","共 "+channels.length+" 个通道");
  } catch(e){if(detailDevice?.id===id)text("detail-channel-status",e.message);}
}
async function showDetail(device){
  detailDevice=device;
  text("detail-title",device.name);text("detail-address",device.host+":"+device.port);
  rows("detail-channels","",3);
  if(!$("detail-dialog").open)$("detail-dialog").showModal();
  await detailChannels();
}
async function loadRecordingChannels(){
  const id=$("recording-device").value, request=++recordingChannelRequest;
  recordingChannels=[];rows("recording-channels","",4);
  text("recording-channels-status",id?"正在读取通道…":"请选择 NVR，再从指定通道进入。");
  if(!id)return;
  try{
    const result=await api("devices/"+encodeURIComponent(id)+"/channels");
    if(request!==recordingChannelRequest)return;
    recordingChannels=selectable(result);
    rows("recording-channels",recordingChannels.map(c=>"<tr>"+channelCells(c)+"<td>"+
      button("recording-open","录像查询与下载",c.channel)+button("snapshot-open","单次截图",c.channel)+"</td></tr>").join(""),4);
    text("recording-channels-status","共 "+recordingChannels.length+" 个已配置通道");
  }catch(e){if(request===recordingChannelRequest)text("recording-channels-status",e.message);}
}
$("recording-device").addEventListener("change",loadRecordingChannels);
function channelContext(channel){
  const device=availableDevices().find(d=>d.id===$("recording-device").value);
  const row=recordingChannels.find(c=>c.channel===Number(channel));
  if(!device||!row)throw new Error("请选择设备通道");
  return {deviceId:device.id,channel:row.channel,label:device.name+" · "+device.host+":"+device.port+" · 通道 "+row.channel+" · "+row.name};
}
function showRecording(channel){
  recordingView={...channelContext(channel),files:[],job:0};
  text("recording-channel",recordingView.label);
  $("recording-start").value="";$("recording-end").value="";
  window.dashboardTime?.sync($("recording-dialog"));
  text("recording-search-status","");text("recording-job-status","");
  $("recording-file").hidden=true;$("recording-file").removeAttribute("href");
  rows("recording-results","",4);
  $("recording-dialog").showModal();
}
const snapshotButtons=()=>document.querySelectorAll('[data-action="snapshot-live"],[data-action="snapshot-history"]');
function snapshotStatus(message,bad=false){
  text("snapshot-status",message);$("snapshot-status").classList.toggle("bad",bad);
}
function clearSnapshot(view){
  if(view?.url){URL.revokeObjectURL(view.url);view.url=null;}
  $("snapshot-result").hidden=true;
  $("snapshot-image").removeAttribute("src");$("snapshot-save").removeAttribute("href");
}
function showSnapshot(channel){
  const next=channelContext(channel);
  snapshotView?.pending?.abort();
  clearSnapshot(snapshotView);
  snapshotView=next;
  text("snapshot-channel",snapshotView.label);
  $("snapshot-time").value="";snapshotStatus("");
  window.dashboardTime?.sync($("snapshot-dialog"));
  snapshotButtons().forEach(b=>b.disabled=false);
  $("snapshot-dialog").showModal();
}
async function captureSnapshot(history){
  const view=snapshotView;
  if(!view||view.pending)return;
  const time=$("snapshot-time");
  if(history&&(!time.value||!time.validity.valid)){
    snapshotStatus("请选择有效的回放时间",true);
    if(window.dashboardTime)window.dashboardTime.focus(time);else time.focus();
    return;
  }
  const body={device_id:view.deviceId,channel:view.channel,...(history?{time:datetime(time.value)}:{})};
  clearSnapshot(view);view.pending=new AbortController();
  const active=()=>snapshotView===view&&$("snapshot-dialog").open;
  snapshotButtons().forEach(b=>b.disabled=true);
  snapshotStatus(history?"正在从录像取帧…":"正在抓取实时画面…");
  try{
    const response=await api("capture",{method:"POST",body,raw:true,signal:view.pending.signal});
    const jpeg=await response.blob();
    if(!active())return;
    view.url=URL.createObjectURL(jpeg);
    $("snapshot-image").src=view.url;$("snapshot-save").href=view.url;
    $("snapshot-save").download="channel-"+view.channel+(history?"-playback":"-live")+".jpg";
    $("snapshot-result").hidden=false;
    const osd=response.headers.get("X-Capture-Osd-Time");
    snapshotStatus(history?(osd?"实际取帧时间："+osd:"回放截图已生成"):"实时截图已生成");
    reload().catch(()=>{});
  }catch(e){if(active())snapshotStatus(e.message,true);}
  finally{
    view.pending=null;
    if(active())snapshotButtons().forEach(b=>b.disabled=false);
  }
}
$("snapshot-dialog").addEventListener("close",()=>{
  if($("snapshot-dialog").open)return;
  snapshotView?.pending?.abort();
  clearSnapshot(snapshotView);snapshotView=null;
});
const recordingEndpoint=(view,action)=>"devices/"+encodeURIComponent(view.deviceId)+"/channels/"+view.channel+"/"+action;
function recordingRange(){
  const start=$("recording-start").value,end=$("recording-end").value;
  if(!start||!end||start>=end)throw new Error("请选择有效录像时间段");
  const sec=s=>s.length===16?s+":00":s;
  return {startTime:sec(start),endTime:sec(end)};
}
function renderRecordingFiles(view){
  rows("recording-results",view.files.map((f,i)=>{
    const copies=f.localArtifacts||[];
    const size=formatBytes(f.fileSize);
    const exact=size==="—"?"":' title="'+esc(f.fileSize)+' B"';
    return "<tr><td>"+esc(f.startTime)+"</td><td>"+esc(f.endTime)+"</td><td"+exact+">"+size+
      "</td><td>"+button("recording-file-download","下载这段",i)+
      copies.map(c=>button("recording-local-delete",copies.length===1?"删除本地副本":
        "删除本地副本（"+(c.mode==="native"?"设备原格式":({0:"主码流",1:"子码流",2:"第三码流"}[c.stream_type]||"MP4"))+"）",c.id)).join("")+"</td></tr>";
  }).join(""),4);
}
async function removeRecordingCopy(id){
  const view=recordingView;
  if(!view?.files.some(f=>(f.localArtifacts||[]).some(c=>c.id===id)))return;
  if(!confirm("只删除服务器上的本地副本，不会删除 NVR 的录像。继续？"))return;
  const response=await fetch("/nvr/artifacts/"+encodeURIComponent(id),{method:"DELETE",cache:"no-store"});
  if(!response.ok)throw new Error((await response.json().catch(()=>({}))).msg||"无法删除本地副本");
  if(recordingView===view){
    for(const f of view.files) if(f.localArtifacts)f.localArtifacts=f.localArtifacts.filter(c=>c.id!==id);
    if(view.artifactId===id){$("recording-file").hidden=true;text("recording-job-status","本地副本已移除");}
    renderRecordingFiles(view);
  }
  toast("本地副本已移除，NVR 录像保留");
}
const clipDigits=value=>String(value??"").replace(/[^0-9]/g,"").slice(0,14);
async function recordingSearch(){
  const view=recordingView;
  if(!view)return;
  const range=recordingRange();
  const version=(view.query||0)+1;view.query=version;
  view.files=[];rows("recording-results","",4);
  text("recording-search-status","查询中…");
  try{
    const result=await api(recordingEndpoint(view,"records/search"),{method:"POST",body:range});
    if(recordingView!==view||view.query!==version)return;
    view.files=result.data?.files||[];
    renderRecordingFiles(view);
    text("recording-search-status","共 "+view.files.length+" 段录像");
  }catch(e){if(recordingView===view&&view.query===version)text("recording-search-status",e.message);}
}
async function recordingDownload(range){
  const view=recordingView;
  if(!view)return;
  const job=++view.job, active=()=>recordingView===view&&view.job===job;
  view.artifactId=null;
  text("recording-job-status","提交下载任务…");$("recording-file").hidden=true;
  try{
    const result=await api(recordingEndpoint(view,"download"),{method:"POST",body:range});
    let task=result.data;
    if(!task?.taskId)throw new Error("未取得下载任务");
    for(let i=0;i<300&&active();i++){
      if(task.status==="COMPLETED"){
        if(task.artifactAvailable===false)throw new Error("录像文件已清理，可重新提交");
        view.artifactId=task.artifactId;
        if(task.artifactId&&task.artifactAvailable!==false){
          const row=view.files.find(f=>clipDigits(f.startTime)===clipDigits(task.startTime)&&clipDigits(f.endTime)===clipDigits(task.endTime));
          if(row&&!(row.localArtifacts||[]).some(c=>c.id===task.artifactId)){
            (row.localArtifacts??=[]).push({id:task.artifactId,fileName:task.fileName,mode:task.mode,stream_type:task.stream_type||0});
            renderRecordingFiles(view);
          }
        }
        const link=$("recording-file");
        link.href=base+"/download/"+encodeURIComponent(task.taskId)+"/file";
        link.hidden=false;text("recording-job-status",task.reused?"已复用服务器录像":"录像已就绪");
        return;
      }
      if(["CANCELED","FAILED","INTERRUPTED"].includes(task.status))throw new Error(task.error||"任务已终止");
      text("recording-job-status",task.status==="QUEUED"?"已排队，可在下载任务中查看":"正在下载 · "+(task.progress||0)+"%");
      await new Promise(resolve=>setTimeout(resolve,1000));
      if(!active())return;
      const r=await fetch(base+"/download/"+encodeURIComponent(task.taskId),{cache:"no-store"});
      const j=await r.json();
      if(!r.ok||j.code!==0)throw new Error(j.msg||"无法查询下载进度");
      task=j.data;
    }
    if(active())text("recording-job-status","仍在执行，请在下载任务中查看");
  }catch(e){if(active())text("recording-job-status",e.message);}
}
$("recording-dialog").addEventListener("close",()=>{recordingView=null;});
for(const id of ["recording-start","recording-end"])$(id).addEventListener("input",()=>{
  const view=recordingView;if(!view)return;
  view.query=(view.query||0)+1;view.files=[];rows("recording-results","",4);text("recording-search-status","");
});
function showInspection(info){
  text("device-profile",deviceSummary(info)+" · "+(info.channels||[]).length+" 个通道");
  rows("device-channels",(info.channels||[]).map(c=>"<tr><td>"+esc(c.channel)+"</td><td>"+
       esc(c.name)+"</td><td>"+esc(statusLabel(c))+"</td></tr>").join(""),3);
  text("device-channel-summary","通道信息 · "+(info.channels||[]).length+" 个");
  $("device-inspection").hidden=false;
}
function showDevice(d){
  const f=$("device-form");f.reset();
  for(const k of ["id","host","port","username"])if(d?.[k]!==undefined)input(f,k).value=d[k];
  text("device-title",d?"编辑海康设备":"新增海康设备");text("device-profile",d?deviceSummary(d):"");
  $("device-inspection").hidden=true;$("device-inspection").open=false;rows("device-channels","",3);
  if(!$("device-dialog").open)$("device-dialog").showModal();
}
function fillPlan(p,media=p?.media_type||"snapshot"){
  if(!availableDevices().length){showTab("devices");showDevice();toast("请先添加海康设备");return}
  const f=$("plan-form");f.reset();input(f,"media_type").value=media;
  for(const k of ["id","name","mode","kind","interval_seconds","daily_start","daily_end","start_date","end_date",
    "picture_size","jpeg_quality","history_kind","history_start","history_end","history_interval_seconds","stream_type","duration_seconds"]){
    if(p?.[k]!==undefined)input(f,k).value=p[k];
  }
  input(f,"times").value=(p?.times||[]).join("\n");
  input(f,"history_times").value=(p?.history_times||[]).join("\n");
  input(f,"enabled").checked=p?.enabled??true;input(f,"upload").checked=p?.upload??false;
  state.targets=p?.targets.map(x=>({device_id:x.device_id,channels:x.channels==="all"?"all":[...x.channels]}))||
    [{device_id:"",channels:[]}];
  text("plan-title",(p?"编辑":"新建")+(media==="video"?"视频保存计划":"截图计划"));
  window.dashboardTime?.sync(f);
  renderTargets();conditions();$("plan-dialog").showModal();
  for(const target of state.targets) if(availableDevices().some(d=>d.id===target.device_id)) refreshTarget(target.device_id);
}
async function refreshTarget(id){
  if(!id)return;
  try{
    const rows=await api("devices/"+id+"/channels");
    state.channels.set(id,rows);
    if($("plan-dialog").open)renderTargets();
  }catch(e){toast(e.message,true);}
}
const planChannelSummary=(chosen,count)=>"通道列表 · 已选 "+chosen+" / "+count;
function renderTargets(){
  const isVideo=input($("plan-form"),"media_type").value==="video";
  $("target-editor").innerHTML=state.targets.map((t,i)=>{
    const opts=deviceOptions(t.device_id,t);
    const choices=selectable(state.channels.get(t.device_id)||[]);
    const all=t.channels==="all", chosen=all?[]:t.channels;
    const missing=chosen.filter(ch=>!choices.some(c=>c.channel===ch));
    return '<div class="target" data-index="'+i+'"><select data-target="device_id" aria-label="NVR">'+opts+
      '</select>'+button("target-discover","刷新通道",i)+(isVideo?"":button("target-remove","移除",i))+
      '<div class="target-channels">'+(!isVideo&&t.device_id?'<label class="check"><input type="checkbox" data-all'+(all?" checked":"")+(!choices.length&&!all?" disabled":"")+'>全选已配置通道</label>':"")+
      (choices.length?'<details class="channel-fold"'+(t.expanded?" open":"")+'><summary>'+planChannelSummary(all?choices.length:chosen.length-missing.length,choices.length)+'</summary><div class="channel-items">'+choices.map(c=>'<label><input type="'+(isVideo?"radio":"checkbox")+'" name="target-channel-'+i+'" data-channel="'+esc(c.channel)+'"'+
        (all||chosen.includes(c.channel)?" checked":"")+(all?" disabled":"")+'>'+esc(c.channel)+' '+esc(c.name)+'（'+esc(statusLabel(c))+'）</label>').join("")+'</div></details>':"")+
      (missing.length?'<small class="missing-channels">未发现的通道：'+esc(missing.join("、"))+'，请重新选择</small>':'')+
      (!t.device_id?'<small>先选择 NVR</small>':!choices.length?'<small>暂无已配置通道，可点刷新</small>':'')+'</div></div>';
  }).join("");
  $("target-editor").querySelectorAll(".channel-fold").forEach(fold=>{
    const target=state.targets[+fold.closest("[data-index]").dataset.index];
    fold.addEventListener("toggle",()=>{if(fold.isConnected)target.expanded=fold.open;});
  });
}
function conditions(){
  const f=$("plan-form"), hist=input(f,"mode").value==="history";
  const video=input(f,"media_type").value==="video";
  if(video){input(f,"kind").value="interval";input(f,"history_kind").value="interval";}
  document.querySelectorAll("[data-snapshot-only]").forEach(e=>e.hidden=video);
  document.querySelectorAll("[data-video-only]").forEach(e=>e.hidden=!video);
  f.querySelector('[data-action="target-add"]').hidden=video;
  $("plan-stream").hidden=!hist&&!video;
  $("history-fields").hidden=!hist;$("live-fields").hidden=hist;
  document.querySelectorAll("[data-rule]").forEach(e=>e.hidden=e.dataset.rule!==input(f,"kind").value);
  document.querySelectorAll("[data-history]").forEach(e=>e.hidden=e.dataset.history!==input(f,"history_kind").value);
}
function datetime(v){return v.length===16?v+":00":v;}
function lines(v){return v.split(/\r?\n/).map(x=>x.trim()).filter(Boolean);}
function preview(blob){
  if(imageUrl)URL.revokeObjectURL(imageUrl);
  imageUrl=URL.createObjectURL(blob);$("preview").src=imageUrl;$("download").href=imageUrl;
  $("preview-dialog").showModal();
}
document.addEventListener("click",async e=>{
  const b=e.target.closest("button");if(!b)return;
  if(b.dataset.tab){showTab(b.dataset.tab);return}
  if(b.dataset.close){$(b.dataset.close).close();return}
  const {action,id}=b.dataset;if(!action)return;
  if(action==="snapshot-live"||action==="snapshot-history"){
    await captureSnapshot(action==="snapshot-history");return;
  }
  b.disabled=true;
  try{
    const device=state.devices.find(x=>x.id===id),plan=state.plans.find(x=>x.id===id);
    switch(action){
      case "device-detail":await showDetail(device);break;
      case "detail-channels":await detailChannels();break;
      case "recording-open":showRecording(id);break;
      case "show-downloads":{
        const dialog=b.closest("dialog");
        if(dialog?.open)dialog.close();
        showTab("downloads");
        $("artifactRefresh").focus({preventScroll:true});
        break;
      }
      case "snapshot-open":showSnapshot(id);break;
      case "recording-search":await recordingSearch();break;
      case "recording-download":await recordingDownload(recordingRange());break;
      case "recording-local-delete":await removeRecordingCopy(id);break;
      case "recording-file-download":{const f=recordingView?.files[+id];if(f)await recordingDownload({startTime:f.startTime,endTime:f.endTime});break;}
      case "reload":await reload(true);break;
      case "device-new":showTab("devices");showDevice();break;
      case "device-edit":showDevice(device);break;
      case "device-delete":if(confirm("删除设备？")){await api("devices/"+id,{method:"DELETE"});await reload();}break;
      case "discover":{
        const j=formData($("device-form"));j.port=+j.port;
        if(!j.host||!j.username)throw new Error("请先填写设备地址和账号");
        if(!j.password&&j.id){
          const saved=state.devices.find(d=>d.id===j.id);
          if(!saved||saved.host!==j.host||saved.port!==j.port||saved.username!==j.username)
            throw new Error("连接信息已更改，请重新输入密码");
        }
        showInspection(await (j.id&&!j.password?api("devices/"+j.id+"/info"):api("inspect",{method:"POST",body:j})));break;
      }
      case "plan-new":showTab("plans");fillPlan();break;
      case "video-new":showTab("video-plans");fillPlan(undefined,"video");break;
      case "plan-edit":fillPlan(plan);break;
      case "plan-delete":if(confirm("删除计划？执行记录仍保留。")){await api("plans/"+id,{method:"DELETE"});await reload();}break;
      case "plan-run":await api("plans/"+id+"/run",{method:"POST",body:{}});await reload();toast("已排队，结果见执行记录");break;
      case "target-add":{
        if(state.targets.length<Math.min(16,availableDevices().length)&&state.targets.every(t=>t.device_id)){
          state.targets.push({device_id:"",channels:[]});renderTargets();
        }else toast("请先选好 NVR，且不要重复添加");
        break;
      }
      case "target-remove":state.targets.splice(+id,1);renderTargets();break;
      case "target-discover":await refreshTarget(state.targets[+id]?.device_id);break;
      case "record-video":{
        if(window.showSaveFilePicker&&window.isSecureContext) {
          const selected=await window.showSaveFilePicker({suggestedName:id+".mp4",
            types:[{description:"MP4",accept:{"video/mp4":[".mp4"]}}]});
          const response=await fetch(base+"/manage/records/"+id+"/video",{cache:"no-store"});
          if(!response.ok)throw new Error("无法读取录像，文件可能已清理");
          await response.body.pipeTo(await selected.createWritable());
        } else {
          const blob=await api("records/"+id+"/video",{binary:true}),url=URL.createObjectURL(blob);
          const a=document.createElement("a");a.href=url;a.download=id+".mp4";a.click();setTimeout(()=>URL.revokeObjectURL(url),60000);
        }
        break;
      }
      case "record-image":preview(await api("records/"+id+"/image",{binary:true}));break;
    }
  }catch(err){toast(err.message,true)}finally{b.disabled=false}
});
$("plan-form").addEventListener("change",conditions);
$("target-editor").addEventListener("change",e=>{
  const row=e.target.closest("[data-index]");if(!row)return;
  const t=state.targets[+row.dataset.index];
  if(e.target.dataset.target==="device_id"){
    t.device_id=e.target.value;
    t.channels=[];t.expanded=false;renderTargets();refreshTarget(t.device_id);
  } else if(e.target.hasAttribute("data-all")||e.target.hasAttribute("data-channel")){
    const inputs=[...row.querySelectorAll("[data-channel]")];
    if(e.target.hasAttribute("data-all")){
      const all=e.target.checked;
      t.channels=all?"all":[];
      for(const checkbox of inputs){checkbox.checked=all;checkbox.disabled=all;}
    }else{
      t.channels=inputs.filter(x=>x.checked).map(x=>Number(x.dataset.channel));
    }
    row.querySelector(".missing-channels")?.remove();
    const summary=row.querySelector("summary");
    if(summary)summary.textContent=planChannelSummary(t.channels==="all"?inputs.length:t.channels.length,inputs.length);
  }
});
const submit=(id,handler)=>{
  const form=$(id);
  form.addEventListener("submit",async e=>{
    e.preventDefault();const b=e.submitter;
    if(b)b.disabled=true;
    try{await handler(form,formData(form));}catch(err){toast(err.message,true)}finally{if(b)b.disabled=false;}
  });
};
submit("device-form",async(f,j)=>{
  j.port=+j.port;const id=j.id;delete j.id;
  await api(id?"devices/"+id:"devices",{method:id?"PUT":"POST",body:j});$("device-dialog").close();await reload();toast("设备已保存");
});
submit("plan-form",async(f,j)=>{
  const id=j.id;delete j.id;
  j.enabled=input(f,"enabled").checked;j.upload=input(f,"upload").checked;
  for(const k of ["interval_seconds","picture_size","jpeg_quality","history_interval_seconds","stream_type","duration_seconds"])j[k]=+j[k];
  j.times=lines(j.times);j.history_times=lines(j.history_times).map(datetime);
  j.history_start=datetime(j.history_start);j.history_end=datetime(j.history_end);
  j.targets=state.targets.map(t=>{
    if(!supportedDevice(state.devices.find(d=>d.id===t.device_id)))throw new Error("请选择海康设备");
    const choice=selectable(state.channels.get(t.device_id)||[]);
    if(t.channels==="all"){
      if(!choice.length)throw new Error("所选 NVR 没有已配置通道");
      return{device_id:t.device_id,channels:"all"};
    }
    if(!t.channels.length||!t.channels.every(ch=>choice.some(c=>c.channel===ch)))
      throw new Error("请从设备返回的列表选择通道");
    return{device_id:t.device_id,channels:t.channels};
  });
  await api(id?"plans/"+id:"plans",{method:id?"PUT":"POST",body:j});$("plan-dialog").close();await reload();toast("计划已保存");
});
submit("storage-form",async(f,j)=>{
  for(const k of ["force_path_style","clear_secret","clear_token"])j[k]=input(f,k).checked;
  await api("storage",{method:"PUT",body:j});input(f,"secret_access_key").value="";input(f,"session_token").value="";
  input(f,"clear_secret").checked=false;input(f,"clear_token").checked=false;await reload(true);toast("OSS 配置已保存");
});
$("preview-dialog").addEventListener("close",()=>{
  if(imageUrl){URL.revokeObjectURL(imageUrl);imageUrl=null;}$("preview").removeAttribute("src");
});
if(location.hash==="#downloads")showTab("downloads");
window.addEventListener("hashchange",()=>{
  if(location.hash==="#downloads")showTab("downloads");
  else if(!$("taskList").closest("[data-panel]").hidden)showTab("overview");
});
reload(true).catch(e=>{text("connection","连接失败");$("connection").className="badge bad";toast(e.message,true)});
setInterval(()=>{if(!document.hidden)reload().catch(()=>{text("connection","连接失败");$("connection").className="badge bad";});},5000);
