"use strict";
// 双月日历时间范围选择器，UI 借鉴 hk-stream-hub 的 el-date-picker datetimerange。
// 只做增量增强：选中后把值写回既有的 datetime-local input，并触发 input/change，
// 因此不改动 time-picker.js / 后端接口 / 测试契约。
(() => {
  const $ = id => document.getElementById(id);
  const dialog = $("range-picker-dialog");
  if (!dialog || typeof dialog.showModal !== "function") return;

  const startField = $("range-start"), endField = $("range-end");
  const shortcutsEl = $("range-shortcuts"), monthsEl = $("range-months");
  const errorEl = $("range-error"), hintEl = $("range-hint");
  const pad = (n, w = 2) => String(n).padStart(w, "0");
  const dayKey = d => `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}`;

  function parse(value) {
    const m = String(value || "").match(/^(\d{4})-(\d{2})-(\d{2})[T ](\d{2}):(\d{2})(?::(\d{2}))?/);
    if (!m) return null;
    return new Date(+m[1], +m[2] - 1, +m[3], +m[4], +m[5], +(m[6] || 0));
  }
  function toInput(d) {
    return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}T${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`;
  }
  function normalize(value) {
    let s = String(value || "").replace(" ", "T");
    if (/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}$/.test(s)) s += ":00";
    return s;
  }
  const shortcuts = [
    { text: "最近 1 小时", value: () => { const end = new Date(); return [new Date(end.getTime() - 3600000), end]; } },
    { text: "今天", value: () => { const b = new Date(); b.setHours(0, 0, 0, 0); return [b, new Date()]; } },
    { text: "昨天", value: () => {
      const b = new Date(); b.setDate(b.getDate() - 1); b.setHours(0, 0, 0, 0);
      const e = new Date(); e.setDate(e.getDate() - 1); e.setHours(23, 59, 59, 0);
      return [b, e];
    } },
    { text: "最近 24 小时", value: () => { const end = new Date(); return [new Date(end.getTime() - 86400000), end]; } },
  ];

  let active = null;
  let viewYear = 0, viewMonth = 0, picking = "start";

  function setFields(start, end) {
    startField.value = start ? toInput(start) : "";
    endField.value = end ? toInput(end) : "";
    errorEl.textContent = "";
  }
  function renderMonth(year, month) {
    const wrap = document.createElement("div");
    wrap.className = "range-month";
    const title = document.createElement("div");
    title.className = "range-month-title";
    title.textContent = `${year} 年 ${month + 1} 月`;
    const grid = document.createElement("div");
    grid.className = "range-month-grid";
    for (const w of ["日", "一", "二", "三", "四", "五", "六"]) {
      const node = document.createElement("span");
      node.className = "range-weekday"; node.textContent = w; grid.append(node);
    }
    const first = new Date(year, month, 1).getDay();
    const days = new Date(year, month + 1, 0).getDate();
    const sd = parse(startField.value), ed = parse(endField.value);
    const sKey = sd ? dayKey(sd) : null, eKey = ed ? dayKey(ed) : null;
    for (let i = 0; i < first; i++) {
      const node = document.createElement("span"); node.className = "range-day empty"; grid.append(node);
    }
    for (let d = 1; d <= days; d++) {
      const key = dayKey(new Date(year, month, d));
      const node = document.createElement("button");
      node.type = "button"; node.className = "range-day"; node.textContent = d;
      node.dataset.date = key;
      node.setAttribute("aria-label", `${year}年${month + 1}月${d}日`);
      if (sKey && eKey && key > sKey && key < eKey) node.classList.add("in-range");
      if (key === sKey) node.classList.add("is-start");
      if (key === eKey) node.classList.add("is-end");
      if (key === sKey || key === eKey) node.classList.add("selected");
      grid.append(node);
    }
    wrap.append(title, grid);
    return wrap;
  }
  function renderMonths() {
    monthsEl.textContent = "";
    monthsEl.append(renderMonth(viewYear, viewMonth));
    const next = new Date(viewYear, viewMonth + 1, 1);
    monthsEl.append(renderMonth(next.getFullYear(), next.getMonth()));
  }
  function shift(months) {
    const d = new Date(viewYear, viewMonth + months, 1);
    viewYear = d.getFullYear(); viewMonth = d.getMonth();
    renderMonths();
  }

  shortcuts.forEach((shortcut, i) => {
    const node = document.createElement("button");
    node.type = "button"; node.dataset.shortcut = i; node.textContent = shortcut.text;
    shortcutsEl.append(node);
  });
  shortcutsEl.addEventListener("click", event => {
    const node = event.target.closest("button[data-shortcut]");
    if (!node) return;
    const [start, end] = shortcuts[+node.dataset.shortcut].value();
    setFields(start, end);
    viewYear = start.getFullYear(); viewMonth = start.getMonth();
    picking = "start"; renderMonths();
  });

  monthsEl.addEventListener("click", event => {
    const node = event.target.closest("button[data-date]");
    if (!node) return;
    const [y, m, d] = node.dataset.date.split("-").map(Number);
    const clicked = new Date(y, m - 1, d);
    const currentStart = parse(startField.value);
    if (picking === "start" || !currentStart || clicked < currentStart) {
      startField.value = toInput(new Date(y, m - 1, d, 0, 0, 0));
      endField.value = ""; picking = "end";
      hintEl.textContent = "再点一次选择结束时间";
    } else {
      endField.value = toInput(new Date(y, m - 1, d, 23, 59, 59));
      picking = "start";
      hintEl.textContent = "点击日期可重新选择时间段";
    }
    errorEl.textContent = ""; renderMonths();
  });

  for (const field of [startField, endField]) field.addEventListener("input", () => {
    errorEl.textContent = ""; renderMonths();
  });
  $("range-prev").addEventListener("click", () => shift(-2));
  $("range-prev-one").addEventListener("click", () => shift(-1));
  $("range-next-one").addEventListener("click", () => shift(1));
  $("range-next").addEventListener("click", () => shift(2));
  $("range-clear").addEventListener("click", () => {
    startField.value = ""; endField.value = ""; picking = "start";
    errorEl.textContent = "";
    hintEl.textContent = "点击日期选择开始时间，再点一次选择结束时间";
    renderMonths();
  });
  $("range-cancel").addEventListener("click", () => dialog.close());
  $("range-confirm").addEventListener("click", () => {
    const start = normalize(startField.value), end = normalize(endField.value);
    if (!start || !end) { errorEl.textContent = "请选择开始和结束时间"; return; }
    if (start >= end) { errorEl.textContent = "结束时间须晚于开始时间"; return; }
    active.start.value = start; active.end.value = end;
    for (const input of [active.start, active.end]) {
      input.dispatchEvent(new Event("input", { bubbles: true }));
      input.dispatchEvent(new Event("change", { bubbles: true }));
    }
    dialog.close();
  });
  dialog.addEventListener("close", () => {
    if (!dialog.open) { active?.start.focus({ preventScroll: true }); active = null; }
  });

  function open(startInput, endInput, title) {
    active = { start: startInput, end: endInput };
    $("range-picker-title").textContent = title || "选择录像时间段";
    startField.value = startInput.value || "";
    endField.value = endInput.value || "";
    const base = parse(startInput.value) || new Date();
    viewYear = base.getFullYear(); viewMonth = base.getMonth();
    picking = startInput.value ? "end" : "start";
    hintEl.textContent = picking === "end" ? "再点一次选择结束时间" : "点击日期选择开始时间，再点一次选择结束时间";
    errorEl.textContent = ""; renderMonths(); dialog.showModal();
  }
  for (const node of document.querySelectorAll("[data-range-start]")) {
    node.addEventListener("click", () => {
      const find = key => document.getElementById(key) || document.querySelector(`[name="${key}"]`);
      const startInput = find(node.dataset.rangeStart), endInput = find(node.dataset.rangeEnd);
      if (startInput && endInput) open(startInput, endInput, node.dataset.rangeTitle);
    });
  }
  window.dashboardRange = { open };
})();
