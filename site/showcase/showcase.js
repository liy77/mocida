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
  if(!visible&&instance)update();
}
run.hidden=false;
run.onclick=()=>{if(!loading){playing=!playing;update()}};
new IntersectionObserver(([entry])=>{visible=entry.isIntersecting;update()}).observe(art);
$('.watch').onclick=()=>{ $('video').play().catch(()=>{}); };
const text=await fetch('drop.mui').then(r=>r.text());
for(const piece of text.trim().split(/("[^"]*"|\b(?:App|Glass|Stack|Drop|view)\b)/g)){
  const node=/^("|[A-Za-z])/.test(piece)?document.createElement('span'):document.createTextNode('');
  node.textContent=piece;$('code').append(node);
}
$('#copy').onclick=async e=>{
  try{await navigator.clipboard.writeText(text);e.target.textContent=tr('Copied','Copiado')}
  catch{const range=document.createRange();range.selectNodeContents($('code'));getSelection().removeAllRanges();getSelection().addRange(range);e.target.textContent='Ctrl+C'}
  setTimeout(()=>e.target.textContent=tr('Copy','Copiar'),1600);
};
