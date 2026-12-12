"use strict";
(() => {
  const $=id=>document.getElementById(id);
  const dialog=$("time-wheel-dialog");
  if(!dialog||typeof dialog.showModal!=="function")return;
  const columns=$("time-wheel-columns"), date=$("time-wheel-date"), ms=$("time-wheel-ms");
  const mappings=new Map();
  const pad=(n,width=2)=>String(n).padStart(width,"0");
  let active=null;

  function wheel(label,max,index){
    const box=document.createElement("div");
    box.className="time-wheel-column";
    const heading=document.createElement("div"), list=document.createElement("div");
    heading.className="time-wheel-label";heading.id="wheel-heading-"+index;heading.textContent=label;
    list.className="time-wheel-list";list.tabIndex=0;list.setAttribute("role","listbox");
    list.setAttribute("aria-labelledby",heading.id);
    const options=Array.from({length:max+1},(_,value)=>{
      const option=document.createElement("div");
      option.id="wheel-"+index+"-"+value;option.dataset.wheelValue=value;
      option.setAttribute("role","option");option.setAttribute("aria-selected","false");option.textContent=pad(value);
      list.append(option);
      return option;
    });
    box.append(heading,list);columns.append(box);
    const clamp=n=>Math.max(0,Math.min(max,n));
    const row=()=>options[0].offsetHeight||36;
    const read=()=>clamp(Math.round(list.scrollTop/row()));
    let selected=-1;
    function paint(value){
      if(value===selected)return;
      if(selected>=0)options[selected].setAttribute("aria-selected","false");
      selected=value;
      options[value].setAttribute("aria-selected","true");
      list.setAttribute("aria-activedescendant",options[value].id);
    }
    function set(value){value=clamp(value);list.scrollTop=value*row();paint(value);}
    list.addEventListener("scroll",()=>{if(dialog.open)paint(read());},{passive:true});
    list.addEventListener("click",event=>{
      const option=event.target.closest("[data-wheel-value]");
      if(option){set(Number(option.dataset.wheelValue));list.focus({preventScroll:true});}
    });
    list.addEventListener("keydown",event=>{
      const value=read();
      const target={ArrowUp:value-1,ArrowDown:value+1,Home:0,End:max,PageUp:value-5,PageDown:value+5}[event.key];
      if(target!==undefined){event.preventDefault();set(target);}
      if(event.key==="Enter"){event.preventDefault();apply();}
    });
    return {set,read,list};
  }
  const wheels=[wheel("小时",23,0),wheel("分钟",59,1),wheel("秒",59,2)];
  function now(){
    const n=new Date();
    return {date:[n.getFullYear(),n.getMonth()+1,n.getDate()].map(v=>pad(v)).join("-"),
      h:n.getHours(),m:n.getMinutes(),s:n.getSeconds(),ms:""};
  }
  function split(source){
    const peer=source.dataset.timePeer&&$(source.dataset.timePeer);
    const value=source.value||peer?.value||"";
    const match=value.match(/^(?:(\d{4,}-\d{2}-\d{2})T)?(\d{2}):(\d{2})(?::(\d{2})(?:\.(\d{1,3}))?)?$/);
    if(!match)return now();
    return {date:match[1]||"",h:Number(match[2]),m:Number(match[3]),s:Number(match[4]||0),
      ms:match[5]?String(Number(match[5].padEnd(3,"0"))):""};
  }
  function updatePicker(value){
    date.value=value.date;ms.value=value.ms;
    wheels.forEach((wheel,i)=>wheel.set([value.h,value.m,value.s][i]));
    $("time-wheel-error").textContent="";
  }
  function sync(scope=document){
    for(const [source,button] of mappings)if(scope.contains(source)){
      const raw=source.value;
      const value=(/(?:T|^)\d{2}:\d{2}$/.test(raw)?raw+":00":raw).replace("T"," ");
      button.querySelector("span").textContent=value||"请选择";
      button.setAttribute("aria-label",button.dataset.caption+(value?"："+value:"：请选择"));
      button.classList.toggle("is-empty",!value);
    }
  }
  function open(source,button){
    active={source,button};
    const hasDate=source.type==="datetime-local";
    $("time-wheel-title").textContent=button.dataset.caption;
    $("time-wheel-date-row").hidden=!hasDate;
    $("time-wheel-ms-row").hidden=Number(source.step)!==0.001;
    $("time-wheel-clear").hidden=source.required;
    dialog.showModal();
    updatePicker(split(source));
    (hasDate?date:wheels[0].list).focus({preventScroll:true});
  }
  function commit(value){
    const {source,button}=active;
    source.value=value;
    source.dispatchEvent(new Event("input",{bubbles:true}));
    source.dispatchEvent(new Event("change",{bubbles:true}));
    dialog.close();
    button.focus({preventScroll:true});
  }
  function apply(){
    if(!active)return;
    const hasDate=active.source.type==="datetime-local";
    if(hasDate&&(!date.value||!date.validity.valid)){
      $("time-wheel-error").textContent="请选择有效的日期";date.focus();return;
    }
    const hasMs=!$("time-wheel-ms-row").hidden;
    if(hasMs&&!ms.validity.valid){$("time-wheel-error").textContent="毫秒须为 0 到 999 的整数";ms.focus();return;}
    const time=wheels.map(w=>pad(w.read())).join(":");
    const fraction=hasMs&&Number(ms.value)>0?"."+pad(Number(ms.value),3):"";
    commit((hasDate?date.value+"T":"")+time+fraction);
  }
  $("time-wheel-calendar").addEventListener("click",()=>{
    try{if(typeof date.showPicker==="function"){date.showPicker();return;}}catch(_){}
    date.focus();
  });
  $("time-wheel-now").addEventListener("click",()=>updatePicker(now()));
  $("time-wheel-cancel").addEventListener("click",()=>dialog.close());
  $("time-wheel-clear").addEventListener("click",()=>{if(active&&!active.source.required)commit("");});
  $("time-wheel-confirm").addEventListener("click",apply);
  dialog.addEventListener("close",()=>{if(!dialog.open){active?.button.focus({preventScroll:true});active=null;}});
  for(const source of document.querySelectorAll("input[data-time-wheel]")){
    const label=source.closest("label");
    if(!label)continue;
    const field=document.createElement("div"),caption=document.createElement("span"),button=document.createElement("button");
    for(const attr of label.attributes)field.setAttribute(attr.name,attr.value);
    field.classList.add("time-wheel-field");
    caption.textContent=label.textContent.trim();
    button.type="button";button.className="time-wheel-trigger";button.dataset.caption=caption.textContent;
    button.setAttribute("aria-haspopup","dialog");button.setAttribute("aria-controls",dialog.id);
    button.innerHTML='<span></span><span aria-hidden="true">▾</span>';
    source.hidden=true;
    label.replaceWith(field);field.append(caption,source,button);mappings.set(source,button);
    source.addEventListener("input",()=>sync(field));
    button.addEventListener("click",()=>open(source,button));
  }
  sync();
  window.dashboardTime={sync,focus:source=>(mappings.get(source)||source).focus()};
})();
