"use strict";
(() => {
const $ = (id) => document.getElementById(id);
const state = { active: false, tasks: new Map(), dismissed: new Set(), pollTimer: null, polling: false,
  artifactOffset: 0, artifactRequest: 0, taskRequest: 0 };

/* ---------- 工具 ---------- */
let formatBytes;
function shortTime(v) { return v ? v.slice(5) : ''; }  // "MM-DD HH:MM:SS"

async function api(method, url, body) {
  let resp;
  try {
    resp = await fetch('/nvr/' + url, {
      method, cache: 'no-store',
      headers: body ? { 'Content-Type': 'application/json' } : undefined,
      body: body ? JSON.stringify(body) : undefined,
    });
  } catch (err) {
    throw new Error('网络请求失败: ' + err.message);
  }
  if (!(resp.headers.get('content-type') || '').includes('application/json')) {
    if (!resp.ok) throw new Error('HTTP ' + resp.status);
    return resp;
  }
  const j = await resp.json();
  if (!resp.ok || (Object.hasOwn(j, 'code') && j.code !== 0))
    throw new Error(j.error?.message || j.msg || ('HTTP ' + resp.status));
  return j;
}

/* ---------- 提示 ---------- */
let bannerTimer = null;
function showBanner(msg, ok) {
  const b = $('download-banner');
  b.textContent = msg;
  b.className = 'download-banner' + (ok ? ' ok' : '');
  b.hidden=false;
  clearTimeout(bannerTimer);
  if (ok) bannerTimer = setTimeout(() => b.hidden=true, 3000);
}
function addTask(task) {
  // 服务端去重复用原任务时会返回已有 taskId: 更新原条目, 不重复插入
  const existing = state.tasks.get(task.taskId);
  if (existing) { existing.task = task; renderTask(existing); return; }
  const list = $('taskList');
  const placeholder = list.querySelector('.empty');
  if (placeholder) placeholder.remove();
  const el = document.createElement('div');
  el.className = 'task';
  el.innerHTML =
    '<div class="task-top">' +
      '<div class="task-title"></div>' +
      '<div class="progress" aria-hidden="true"><i></i></div>' +
      '<div class="task-stats"></div>' +
      '<span class="pill"></span>' +
      '<div class="task-ops"></div>' +
    '</div>';
  list.prepend(el);
  state.tasks.set(task.taskId, {
    el, task, lastBytes: 0, lastTs: Date.now(), speed: 0,
  });
  renderTask(state.tasks.get(task.taskId));
}

function renderTask(t) {
  const task = t.task;
  const title = t.el.querySelector('.task-title');
  const range = shortTime(task.startTime) + ' ~ ' + shortTime(task.endTime) + '（通道 ' + task.channel + '）';
  if (['FAILED', 'INTERRUPTED'].includes(task.status)) {
    title.innerHTML = '';
    title.append(range + ' ');
    const err = document.createElement('span'); err.className = 'err-text';
    err.textContent = task.error || '下载失败'; title.appendChild(err);
  } else {
    title.textContent = range;
  }
  t.el.querySelector('.progress i').style.width = (task.progress || 0) + '%';
  const stats = formatBytes(task.downloadedBytes ?? 0) + ' / ' + (task.progress || 0) + '%';
  const speed = (task.status === 'RUNNING' && t.speed > 0) ? '，' + formatBytes(t.speed) + '/s' : '';
  t.el.querySelector('.task-stats').textContent = stats + speed;
  const pill = t.el.querySelector('.pill');
  pill.textContent = task.status === 'COMPLETED' && task.artifactAvailable === false ? '文件已清理' :
    task.status === 'INTERRUPTED' ? '已中断' : task.status || '';
  pill.className = 'pill ' + (task.status || '');
  t.el.className = 'task' +
    (task.status === 'COMPLETED' ? ' done' : '') +
    (task.status === 'FAILED' ? ' fail' : '');

  const ops = t.el.querySelector('.task-ops');
  ops.innerHTML = '';
  if (task.status === 'QUEUED' || task.status === 'RUNNING') {
    const cancel = document.createElement('button');
    cancel.className = 'mini'; cancel.type = 'button'; cancel.textContent = '取消';
    cancel.onclick = () => cancelTask(task.taskId);
    ops.appendChild(cancel);
  } else if (task.status === 'COMPLETED' && task.artifactAvailable !== false) {
    const save = document.createElement('button');
    save.className = 'mini save'; save.type = 'button';
    save.textContent = '保存到本地';
    save.onclick = () => triggerSave(task.taskId, task.fileName);
    ops.appendChild(save);
    const del = document.createElement('button');
    del.className = 'mini'; del.type = 'button'; del.textContent = '移出列表';
    del.onclick = () => removeTaskRow(task.taskId);
    ops.appendChild(del);
  } else {
    const del = document.createElement('button');
    del.className = 'mini'; del.type = 'button'; del.textContent = '移出列表';
    del.onclick = () => removeTaskRow(task.taskId);
    ops.appendChild(del);
  }
}

function triggerSave(taskId, fileName) {
  saveUrl('/nvr/download/' + encodeURIComponent(taskId) + '/file', fileName);
}

function saveUrl(url, fileName) {
  const a = document.createElement('a');
  a.href = url;
  if (fileName) a.setAttribute('download', fileName);
  document.body.appendChild(a); a.click(); a.remove();
}

const artifactPageSize = 20;
function artifactButton(text, handler) {
  const button = document.createElement('button');
  button.type = 'button'; button.className = 'mini'; button.textContent = text; button.onclick = handler;
  return button;
}
async function refreshArtifacts() {
  const seq = ++state.artifactRequest;
  const list = $('artifactList');
  try {
    const r = await api('GET', 'artifacts?limit=' + (artifactPageSize + 1) + '&offset=' + state.artifactOffset);
    if (seq !== state.artifactRequest) return;
    const items = r.data || [];
    if (!items.length && state.artifactOffset > 0) {
      state.artifactOffset = Math.max(0, state.artifactOffset - artifactPageSize);
      return refreshArtifacts();
    }
    $('artifactPrev').disabled = state.artifactOffset === 0;
    $('artifactNext').disabled = items.length <= artifactPageSize;
    list.replaceChildren();
    if (!items.length) {
      const empty = document.createElement('div'); empty.className = 'empty'; empty.textContent = '暂无服务器录像文件';
      list.appendChild(empty);
    }
    for (const row of items.slice(0, artifactPageSize)) {
      const section = document.createElement('div'); section.className = 'task';
      const line = document.createElement('div'); line.className = 'task-top';
      const label = document.createElement('div'); label.className = 'task-title';
      label.textContent = row.ip + ' · 通道 ' + row.channel + ' · ' + shortTime(row.startTime) + ' ~ ' + shortTime(row.endTime);
      const info = document.createElement('div'); info.className = 'task-stats';
      info.textContent = formatBytes(row.downloadedBytes) + (row.expiresAt ? ' · 到期 ' + shortTime(row.expiresAt) : '');
      const ops = document.createElement('div'); ops.className = 'task-ops';
      const path = 'artifacts/' + encodeURIComponent(row.artifactId);
      const del = artifactButton('删除服务器文件', async () => {
          if (!confirm('删除服务器上的录像文件？下载任务记录和 OSS 文件不受影响。')) return;
          try {
            await api('DELETE', path);
            const taskRow = state.tasks.get(row.taskId);
            if (taskRow) { taskRow.task.artifactAvailable = false; renderTask(taskRow); }
            await refreshArtifacts();
            showBanner('文件已从服务器文件列表移除', true);
          } catch (e) { showBanner('删除失败: ' + e.message); }
        });
      del.dataset.fileId = row.artifactId;
      ops.append(artifactButton('下载 MP4', () => saveUrl('/nvr/' + path + '/file', row.fileName)), del);
      line.append(label, info, ops); section.appendChild(line); list.appendChild(section);
    }
  } catch (e) {
    if (seq !== state.artifactRequest) return;
    list.textContent = '暂时无法读取服务器文件，可点刷新重试。';
  }
}

async function cancelTask(taskId) {
  try { await api('DELETE', 'download/' + encodeURIComponent(taskId)); } catch (e) { showBanner(e.message); }
  refreshTask(taskId);
}

function removeTaskRow(taskId) {
  const t = state.tasks.get(taskId);
  if (!t) return;
  t.el.remove();
  state.dismissed.add(taskId);
  state.tasks.delete(taskId);
  if (!state.tasks.size) {
    $('taskList').innerHTML = '<div class="empty">暂无任务</div>';
    stopPolling();
  }
}

/* ---------- 轮询 ---------- */
function startPolling() {
  if (!state.active || state.pollTimer || !hasActiveTasks()) return;
  state.pollTimer = setInterval(pollAll, 1000);
  pollAll();
}
function stopPolling() {
  clearInterval(state.pollTimer);
  state.pollTimer = null;
}
const hasActiveTasks=()=>Array.from(state.tasks.values()).some(t=>['QUEUED','RUNNING'].includes(t.task.status));
async function pollAll() {
  if (!state.active || !hasActiveTasks()) { stopPolling(); return; }
  if (state.polling || document.hidden) return;
  state.polling=true;
  try {
    for(const [id,t] of Array.from(state.tasks.entries())){
      if(!state.active)break;
      if(['QUEUED','RUNNING'].includes(t.task.status))await refreshTask(id);
    }
  } finally {
    state.polling=false;
  }
}
async function refreshTask(taskId) {
  const t = state.tasks.get(taskId);
  if (!t) return;
  try {
    const r = await api('GET', 'download/' + encodeURIComponent(taskId));
    if (state.tasks.get(taskId)!==t) return;
    const now = Date.now();
    const prevStatus = t.task.status;
    t.task = r.data;
    // 速度估算
    const dt = (now - t.lastTs) / 1000;
    if (dt >= 0.9) {
      t.speed = Math.max(0, (t.task.downloadedBytes - t.lastBytes) / dt);
      t.lastBytes = t.task.downloadedBytes; t.lastTs = now;
    }
    renderTask(t);
    if (t.task.status === 'COMPLETED' && prevStatus !== 'COMPLETED') refreshArtifacts();

  } catch (e) {
    const pill = t.el.querySelector('.pill');
    if (pill) pill.textContent = '更新失败';
  }
}

/* ---------- 任务标签 ---------- */
async function refreshTasks() {
  const seq=++state.taskRequest;
  try {
    const r=await api('GET','download');
    if(seq!==state.taskRequest||!state.active)return;
    const items=(Array.isArray(r.data)?r.data:[]).filter(task=>!state.dismissed.has(task.taskId));
    const visible=new Set(items.map(task=>task.taskId));
    for(const [id,t] of state.tasks)if(!visible.has(id)){t.el.remove();state.tasks.delete(id);}
    for(const task of items.slice().reverse())addTask(task);
    if(!state.tasks.size)$('taskList').innerHTML='<div class="empty">暂无任务</div>';
    startPolling();
  }catch(e){if(seq===state.taskRequest&&state.active)showBanner('暂时无法读取下载任务: '+e.message);}
}
$('artifactRefresh').onclick=refreshArtifacts;
$('taskRefresh').onclick=refreshTasks;
$('artifactPrev').onclick=()=>{state.artifactOffset=Math.max(0,state.artifactOffset-artifactPageSize);refreshArtifacts();};
$('artifactNext').onclick=()=>{state.artifactOffset+=artifactPageSize;refreshArtifacts();};
window.dashboardDownloads={setActive(active,formatter){
  if(active===state.active)return;
  state.active=active;
  if(active){
    formatBytes=formatter;
    refreshArtifacts();refreshTasks();
  }else{
    stopPolling();state.artifactRequest++;state.taskRequest++;
  }
}};
})();
