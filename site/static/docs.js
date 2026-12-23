import {logo} from './cube.js';

const shell=document.querySelector('#docs');
const slots=Object.fromEntries([...shell.querySelectorAll('[data-ui]')].map(el=>[el.dataset.ui,el]));
const nav=document.querySelector('#topics');
const home=Boolean(slots.cube);
const runtime=document.querySelector('#runtime');
const results=document.querySelector('#results');
let app;
function setMenu(open){
  nav.classList.toggle('open',open);
  slots.menu.setAttribute('aria-expanded',String(open));
}
slots.menu.hidden=false;
slots.menu.onclick=()=>setMenu(!nav.classList.contains('open'));
document.addEventListener('click',e=>{
  if (!e.target.closest('.finder')) results.hidden=true;
  if (!e.target.closest('.nav-inner')) setMenu(false);
});
const mark=home?logo(slots.cube.parentNode,slots.motion):null;
const labels={
  NAV_GUIDE:slots.guide.textContent,NAV_STYLE:slots.style.textContent,NAV_VISUAL:slots.visual.textContent,
  START:slots.start?.textContent,EXPLORE:slots.explore?.textContent,SEARCH:slots.query.placeholder,
  ROOT:new URL('.',location.href).href.slice(0,-1)
};
async function enhance(){
  const [{mount},response]=await Promise.all([import('../play/host.js'),fetch('../docs.mui')]);
  if(!response.ok) throw Error('Missing documentation view');
  let source=await response.text();
  if(!home)source=source.replace(/\/\/ Home[\s\S]*?\/\/ End home/,'');
  source=source.replace(/\b(NAV_GUIDE|NAV_STYLE|NAV_VISUAL|START|EXPLORE|SEARCH|ROOT)\b/g,(_,key)=>labels[key]);
  const order=['brand','guide','mui','style','visual','api','query','menu'];
  if(home)order.push('cube','motion','start','explore','count','increment');
  const extra=[];
  if(slots.filter){
    order.push('filter');
    source=source.replace('mut query', 'mut filterText = signal("")\n  mut query');
    extra.push('TextField(value: filterText, height: 46, onChange: { |v| filterText = v })');
  }
  // The side index is derived from the installed C headers at build time.
  for(const anchor of shell.querySelectorAll('.side a,.lang-switch a')){
    const key='link'+order.length;
    slots[key]=anchor;
    order.push(key);
    extra.push('Link('+JSON.stringify(anchor.textContent)+', url: '+JSON.stringify(anchor.href)+')');
  }
  source=source.replace('// Document controls',extra.join('\n    '));
  let lastMenu=0,lastMotion=0;
  app=await mount(runtime,source,{
    documentFlow:true,
    painters:home?{brandCube:mark.paint}:{},
    onSignals({menuClicks,motionClicks}){
      if(menuClicks!==lastMenu){lastMenu=menuClicks;setMenu(!nav.classList.contains('open'));}
      if(motionClicks!==lastMotion){lastMotion=motionClicks;mark?.toggle();}
    }
  });
  const view=runtime.querySelector('.mui');
  const controls=[...view.querySelectorAll('.control')];
  if(controls.length!==order.length)throw Error('Unexpected documentation layout');
  // Preserve the document landmarks, anchors and selectable articles. Move
  // the actual WASM-bound controls into the responsive document flow.
  view.append(shell);
  for(const [i,key] of order.entries()){
    const control=controls[i], slot=slots[key];
    if(key==='motion')slot.hidden=false;
    for(const attr of slot.attributes){
      if(!['href','class','type','src','height','width'].includes(attr.name))
        control.setAttribute(attr.name,attr.value);
    }
    control.classList.add(...slot.classList);
    if(control.tagName==='A') control.removeAttribute('target');
    if(key==='motion'||key==='menu')control.setAttribute('type','button');
    if(key==='query'&&slot.value) {
      control.value=slot.value;
      control.dispatchEvent(new Event('input'));
    }
    slot.replaceWith(control);
    slots[key]=control;
  }
  if(home){
    slots.cube.setAttribute('aria-hidden','true');
    document.querySelector('.live').hidden=false;
  }
  document.body.dataset.runtime=view.dataset.renderer;
  if(location.hash) document.getElementById(location.hash.slice(1))?.scrollIntoView();
}
enhance().catch(e=>{
  console.warn('MocidaUI documentation',e);
  if(runtime.contains(shell))runtime.before(shell);
  app?.destroy();
});

let index;
const local=[...document.querySelectorAll('#topics a,.module-card,.side a')];
const pages=[...new Map(local.map(el=>[el.href,[el.querySelector('strong')?.textContent||el.textContent,'Mocida',el.href]])).values()];
async function search(){
  const q=slots.query.value.trim().toLowerCase();
  if(!q){results.hidden=true;return;}
  index??=fetch('../symbols.json').then(r=>r.json()).then(rows=>pages.concat(rows)).catch(()=>pages);
  const rows=await index;
  if(q!==slots.query.value.trim().toLowerCase())return;
  const matches=rows.filter(([label])=>label.toLowerCase().includes(q))
    .sort(([a],[b])=>a.toLowerCase().indexOf(q)-b.toLowerCase().indexOf(q)).slice(0,9);
  results.replaceChildren();
  for(const [name,group,url] of matches){
    const link=document.createElement('a'), small=document.createElement('small');
    link.href=url;link.textContent=name;small.textContent=group;
    link.append(small);results.append(link);
  }
  if(!matches.length)results.textContent=results.dataset.empty;
  results.hidden=false;
}
document.querySelector('.finder').addEventListener('input',search);
document.querySelector('.finder').addEventListener('focusin',e=>{if(e.target===slots.query)search()});
document.addEventListener('keydown',e=>{
  if(e.isComposing)return;
  if(e.key==='Escape'){setMenu(false);results.hidden=true;return;}
  if(e.key==='/'&&!e.ctrlKey&&!e.altKey&&!e.metaKey&&!e.target.matches('input,textarea,[contenteditable]')){
    e.preventDefault();slots.query.focus();return;
  }
  if(results.hidden||!e.target.closest('.finder'))return;
  if(e.key==='Enter'&&e.target===slots.query){results.querySelector('a')?.click();return;}
  if(['ArrowDown','ArrowUp'].includes(e.key)){
    e.preventDefault();
    const links=[slots.query,...results.querySelectorAll('a')];
    links[(links.indexOf(e.target)+(e.key==='ArrowDown'?1:-1)+links.length)%links.length].focus();
  }
});
const current=document.querySelector('.side [aria-current]');
if(current){
  const side=current.parentNode;
  side.scrollTop=current.offsetTop-side.clientHeight/2;
  side.scrollLeft=current.offsetLeft-side.clientWidth/2;
}
document.addEventListener('input',e=>{
  if(e.target.id!=='api-filter')return;
  const q=e.target.value.toLowerCase().trim();
  document.querySelectorAll('.api-item').forEach(item=>item.hidden=!item.dataset.name.includes(q));
});
document.querySelectorAll('.lang-switch a').forEach(link=>{
  link.title=link.textContent;
  link.textContent=link.hreflang.toUpperCase();
  link.hash=location.hash;
});

for (const pre of document.querySelectorAll('pre[data-language]')){
  const toolbar=document.createElement('div'),button=document.createElement('button');
  toolbar.className='toolbar';
  toolbar.textContent=pre.dataset.language.toUpperCase()||'Code';
  button.type='button';button.textContent=document.body.dataset.copy;
  button.onclick=async()=>{
    try{
      await navigator.clipboard.writeText(pre.textContent);
      button.textContent=document.body.dataset.copied;
    }catch{
      const range=document.createRange();
      range.selectNodeContents(pre);
      getSelection().removeAllRanges();getSelection().addRange(range);
      button.textContent='Ctrl+C';
    }
    setTimeout(()=>button.textContent=document.body.dataset.copy,1600);
  };
  toolbar.append(button);pre.before(toolbar);
}
