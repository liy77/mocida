import {previewCapsules} from './play/capsules.js';
const $=selector=>document.querySelector(selector);
const pt=(localStorage.getItem('mocida-lang')||navigator.language).startsWith('pt');
const tr=(en,ptBr)=>pt?ptBr:en;
if(pt){
  document.documentElement.lang='pt-BR';
  document.title='Mocida — Interfaces em movimento';
  document.querySelectorAll('[data-pt]').forEach(el=>el.textContent=el.dataset.pt);
  document.querySelectorAll('[data-doc]').forEach(el=>el.href='pt/'+el.dataset.doc);
  $('#language').textContent='EN';
  $('#language').ariaLabel='Switch to English';
}
$('#language').onclick=()=>{localStorage.setItem('mocida-lang',pt?'en':'pt');location.reload()};
previewCapsules($('#glass-preview'));
const hero=$('#hero'),art=$('.art'),run=$('#run'),status=$('#status');
new ResizeObserver(()=>hero.style.transform='scale('+art.clientWidth/640+')').observe(art);
let visible=false,playing=!matchMedia('(prefers-reduced-motion: reduce)').matches,instance,loading=false;
async function update(){
  if(loading)return;
  if(!visible||!playing){
    instance?.destroy();instance=null;hero.replaceChildren();
    run.textContent=tr('Play','Iniciar');
    status.textContent='MocidaUI';
    return;
  }
  if(instance)return;
  loading=true;
  try{
    const [{mount},source]=await Promise.all([import('./play/host.js'),fetch('mark.mui').then(r=>r.text())]);
    instance=await mount(hero,source);
    run.textContent=tr('Pause','Pausar');
    status.textContent=hero.querySelector('.mui').dataset.renderer==='webgpu'?'MocidaUI · WebGPU':'MocidaUI · WASM';
  }catch(e){
    console.error(e);
    run.textContent=tr('Retry','Tentar de novo');
    status.textContent=tr('Preview unavailable','Prévia indisponível');
    playing=false;
  }finally{loading=false}
  if(instance&&(!visible||!playing))update();
}
run.hidden=false;
run.onclick=()=>{if(!loading){playing=!playing;update()}};
new IntersectionObserver(([entry])=>{visible=entry.isIntersecting;update()}).observe(art);
$('.watch').onclick=()=>{ $('video').play().catch(()=>{}); };
const surface=$('#surface'), stage=$('.stage');
const reduced=matchMedia('(prefers-reduced-motion: reduce)');
let selected='lens', mounted, revision=0, inView=false;
new ResizeObserver(()=>surface.style.transform='scale('+stage.clientWidth/440+')').observe(stage);
async function preview(){
  const ticket=++revision;
  mounted?.destroy();
  mounted=null;
  surface.replaceChildren();
  $('#surface-link').hidden=false;
  if(!inView || reduced.matches)return;
  const target=document.createElement('div');
  surface.append(target);
  try{
    const {mount}=await import('./play/host.js');
    if(ticket!==revision)return;
    const view=await mount(target,$('#'+selected).textContent);
    if(ticket!==revision){view.destroy();return}
    mounted=view;
    $('#surface-link').hidden=true;
  }catch(error){
    if(ticket===revision){surface.replaceChildren();console.error(error)}
  }
}
new IntersectionObserver(([entry])=>{inView=entry.isIntersecting;preview()}).observe(stage);
reduced.addEventListener('change',preview);
const choices=document.querySelectorAll('[data-sample]');
for(const button of choices)button.onclick=()=>{
  if(selected===button.dataset.sample)return;
  selected=button.dataset.sample;
  for(const option of choices){
    const active=option===button;
    option.setAttribute('aria-pressed',String(active));
    $('#'+option.dataset.sample).hidden=!active;
  }
  $('#source-link').href=$('#surface-link').href='play/?example='+selected;
  $('#source-link').textContent=selected+'.mui ↗';
  $('.sample pre').scrollTop=0;
  preview();
};
$('#copy').onclick=async e=>{
  const code=$("#"+selected);
  try{await navigator.clipboard.writeText(code.textContent);e.target.textContent=tr('Copied','Copiado')}
  catch{const range=document.createRange();range.selectNodeContents(code);getSelection().removeAllRanges();getSelection().addRange(range);e.target.textContent='Ctrl+C'}
  setTimeout(()=>e.target.textContent=tr('Copy code','Copiar código'),1600);
};
