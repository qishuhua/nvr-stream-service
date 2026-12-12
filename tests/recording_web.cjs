const fs = require('node:fs');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const dashboard = fs.readFileSync('web/dashboard/index.html', 'utf8');
const js = fs.readFileSync('web/dashboard/dashboard.js', 'utf8');
const downloadsJs = fs.readFileSync('web/dashboard/downloads.js', 'utf8');
const files = dashboard.match(/<section data-panel="downloads"[^>]*>([\s\S]*?)<\/section>/)[1];
const device = dashboard.match(/<dialog id="detail-dialog">([\s\S]*?)<\/dialog>/)[1];
const recording = dashboard.match(/<dialog id="recording-dialog"[^>]*>([\s\S]*?)<\/dialog>/)[1];
assert.doesNotMatch(device, /data-action="recording-(search|download)"|type="password"|id="recording-start"/);
assert.deepEqual([...recording.matchAll(/<input id="([^"]+)"/g)].map(m => m[1]), ['recording-start', 'recording-end']);
assert.match(js, /button\("recording-open","录像查询与下载",c\.channel\)/);
assert.match(js, /button\("snapshot-open","单次截图",c\.channel\)/);
const snapshot = dashboard.match(/<dialog id="snapshot-dialog"[^>]*>([\s\S]*?)<\/dialog>/)[1];
assert.match(snapshot, /data-action="snapshot-live"/);
assert.match(snapshot, /data-action="snapshot-history"/);
assert.deepEqual([...snapshot.matchAll(/<input id="([^"]+)"/g)].map(m => m[1]), ['snapshot-time']);
assert.match(js, /const row=recordingChannels\.find/);
assert.doesNotMatch(device, /<th>操作|选作截图通道|录像查询与下载|实时截图预览|回放截图预览/);
assert.match(dashboard, /data-panel="recordings"/);
assert.match(js, /全选已配置通道/);
assert.match(dashboard, /<details id="device-inspection"/);
assert.match(js, /<details class="channel-fold"/);
assert.match(js, /channels\/"\+view\.channel/);
assert.doesNotMatch(files, /<input\b|localStorage|getItem|setItem/);
assert.match(files, /id="artifactList"/);
assert.match(files, /id="taskList"/);
assert.match(dashboard, /data-tab="downloads"/);
assert.match(dashboard, /data-action="show-downloads"/);
assert.doesNotMatch(dashboard, /href="[^"]*tools\//);
assert.equal(fs.existsSync('web/index.html'), false);
assert.doesNotMatch(dashboard, /默认通道|id="capture-dialog"/);
assert.doesNotMatch(js, /default_channel|first\.channel|d\.channel\?\[d\.channel\]|case "capture":/);
assert.match(js, /channels:\[\]/);
assert.match(dashboard, /<script src="\.\/assets\/time-picker\.js" defer>/);
assert.doesNotMatch(dashboard, /href="[^"]*dashboard\//);
assert.match(dashboard, /id="time-wheel-dialog"/);
assert.match(dashboard, /id="recording-start"[^>]*data-time-wheel/);
new vm.Script(fs.readFileSync('web/dashboard/time-picker.js', 'utf8'));
new vm.Script(js);
const cases = [
  [0, '0 B'], [999, '999 B'], [1000, '1 KB'], [2048, '2.05 KB'],
  [1000000, '1 MB'], [1000000000, '1 GB'], [1073476782, '1.07 GB'],
  [999999999, '1 GB'], [null, '—'], [-1, '—'], ['not a size', '—'],
];
const fmt = js.match(/function formatBytes\(value\) \{[\s\S]*?\n\}/)[0];
const format = vm.runInNewContext(fmt + '\nformatBytes');
for (const [input, expected] of cases) assert.equal(format(input), expected);
const renderFiles = js.match(/function renderRecordingFiles\(view\)\{[\s\S]*?\n\}/)[0];
let rendered = '';
vm.runInNewContext(fmt + '\n' + renderFiles +
  '\nrenderRecordingFiles({files:[{fileSize:1073476782},{fileSize:null}]});', {
  esc: value => String(value ?? ''),
  rows: (_id, html) => { rendered = html; },
  button: () => '',
});
assert.match(rendered, /title="1073476782 B">1\.07 GB<\/td>/);
assert.match(rendered, /<td>—<\/td>/);
new vm.Script(downloadsJs);
console.log('PASS: no default NVR channel; recording UI is scoped to a channel row');
