// Run after python build.py mui-web with playwright-core and Chromium or Edge.
const {chromium} = require('playwright-core');
const fs = require('node:fs');
const path = require('node:path');
const http = require('node:http');
const assert = require('node:assert/strict');

const root = path.resolve(__dirname, '../../build/mui-web/dist');
const mime = {'.html':'text/html', '.js':'text/javascript', '.css':'text/css', '.wasm':'application/wasm'};
const server = http.createServer((req, res) => {
  const url=new URL(req.url,'http://localhost');
  const file=url.pathname.startsWith('/assets/')?path.join(root,url.pathname):
    path.join(root,path.basename(url.pathname)||'index.html');
  if (!fs.existsSync(file)) { res.writeHead(404).end(); return; }
  res.setHeader('Content-Type', mime[path.extname(file)] || 'text/plain');
  fs.createReadStream(file).pipe(res);
});

async function check(browser, fallback) {
  const page = await browser.newPage({viewport:{width:580, height:590}});
  const errors = [];
  page.on('pageerror', error => errors.push(error.message));
  page.on('console', msg => { if (msg.type()==='error') errors.push(msg.text()); });
  if (fallback) await page.addInitScript(() => Object.defineProperty(navigator,'gpu',{value:undefined}));
  await page.goto('http://127.0.0.1:' + server.address().port);
  await page.waitForSelector('#app[aria-busy=false]', {state:'attached'});
  assert.deepEqual(errors, []);
  assert.equal(await page.locator('.mui').getAttribute('data-renderer'), fallback?'css':'webgpu');
  const field = page.locator('input[type=text]');
  await field.fill('Atlântico');
  await field.press('Enter');
  await page.getByRole('slider').press('ArrowLeft');
  await page.getByRole('switch').click();
  assert(await page.getByRole('button').isDisabled());
  await page.getByRole('switch').click();
  await page.getByRole('button').click();
  const output = await page.locator('#app').innerText();
  assert(output.includes('Atlântico · Confirmações: 1 · Variações: 1'));
  assert(output.includes('Maré · 71%'));
  await page.setViewportSize({width:385,height:590});
  await page.waitForFunction(() => document.querySelector('.mui').clientWidth===385);

  // Sample the composited frame, so an empty WebGPU canvas cannot pass.
  const png = (await page.screenshot()).toString('base64');
  const [left,right] = await page.evaluate(async data => {
    const image = new Image();
    image.src = 'data:image/png;base64,'+data;
    await image.decode();
    const canvas = document.createElement('canvas');
    canvas.width = image.width;
    canvas.height = image.height;
    const ctx = canvas.getContext('2d');
    ctx.drawImage(image,0,0);
    return [44,340].map(x => Array.from(ctx.getImageData(x,100,1,1).data));
  }, png);
  assert(left[2] > left[0]+50 && right[1] > left[1]+15, 'missing gradient');
  // A real application callback, independent of the demo registration.
  const custom=await page.evaluate(async ()=>{
    const {mount}=await import('./host.js');
    const root=document.createElement('div');
    document.body.append(root);
    const src='view Art() { VStack() { Canvas(id: "wave", height: 80) } }';
    let missing=false;
    try {await mount(root,src);} catch(e) {missing=e.message.includes('wave');}
    let frames=0;
    const app=await mount(root,src,{painters:{wave(p) {
      p.fillRect(0,0,p.width,p.height,0x102030ff);
      p.save(); p.clipRect(0,0,160,75); p.translate(3,4); p.rotate(.02);
      p.drawPixels(new Uint32Array([0xffff0000,0xff00ff00]),2,1,50,5);
      p.beginPath(); p.moveTo(5,45); p.bezierCurveTo(50,1,80,72,150,45); p.stroke(3,0xff9966ff);
      p.fillPolygon([[0,0],[30,0],[20,10],[30,20],[0,20]],0x3366ffff);
      p.restore();
      if (++frames===1) p.invalidate();
    }}});
    await new Promise(resolve=>requestAnimationFrame(()=>requestAnimationFrame(resolve)));
    const backend=root.querySelector('canvas.control').dataset.renderer;
    app.resize(432,300);
    app.destroy();
    const empty=!root.childElementCount;
    root.remove();
    return {missing,backend,empty,repaint:frames>=3};
  });
  assert.deepEqual(custom,{missing:true,backend:fallback?'2d':'webgpu',empty:true,repaint:true});
  assert.deepEqual(errors, []);
  console.log(fallback?'CSS fallback passed':'WebGPU passed',left,right);
  await page.close();
}

async function fixtures(browser) {
  const page=await browser.newPage({viewport:{width:820,height:760}});
  let name;
  const failures=[];
  page.on('pageerror',e=>failures.push([name,e.message]));
  page.on('console',m=>{
    if (m.type()==='error'||(m.type()==='warning'&&/GPU|shader|binding|validation/i.test(m.text())))
      failures.push([name,m.text().slice(0,260)]);
  });
  const url='http://127.0.0.1:'+server.address().port;
  const samples=JSON.parse(fs.readFileSync(path.join(root,'examples.json'),'utf8')).map(n=>n+'.mui');
  const sources=fs.readdirSync(path.resolve(__dirname,'../../mui/examples')).filter(n=>/\.mui$/.test(n));
  assert(sources.every(n=>samples.includes(n)),'incomplete example package');
  await page.goto(url+'/examples.html');
  await page.waitForSelector('nav a');
  assert.equal(await page.locator('nav a').count(),samples.length);
  for (name of samples) {
    try {
      await page.goto(url+'/index.html?example='+name.slice(0,-4));
      await page.waitForSelector('#app[aria-busy=false]',{state:'attached',timeout:15000});
      const error=await page.locator('#error').textContent();
      if (error) throw Error(error);
      assert.equal(await page.locator('.mui').getAttribute('data-renderer'),'webgpu');
      const surfaces=page.locator('canvas.control[data-renderer=webgpu]');
      for (const el of await surfaces.all()) {
        assert.equal(await el.getAttribute('data-renderer'),'webgpu');
        const png=await el.screenshot({timeout:3500});
        const colors=await page.evaluate(async png=>{
          const bitmap=await createImageBitmap(await (await fetch('data:image/png;base64,'+png)).blob());
          const ctx=new OffscreenCanvas(bitmap.width,bitmap.height).getContext('2d');
          ctx.drawImage(bitmap,0,0);
          const data=ctx.getImageData(0,0,bitmap.width,bitmap.height).data;
          return new Set(new Uint32Array(data.buffer)).size;
        },png.toString('base64'));
        assert(colors>2,'empty viewport '+colors);
      }
      const action=kind=>page.locator('[data-action="'+kind+'"]');
      const hasText=async text=>assert((await page.locator('#app').innerText()).includes(text),text);
      const wheel=async (x,y,d)=>{
        const b=await page.locator('.mui').boundingBox();
        await page.mouse.move(b.x+x,b.y+y);
        await page.mouse.wheel(0,d);
        await page.waitForTimeout(200);
      };
      if (name==='native_menu.mui') {
        const fields=page.getByRole('textbox');
        await fields.first().fill('Meu \u00d3rbita');
        await fields.last().fill('Glass\nMenu');
        assert.equal(await fields.last().inputValue(),'Glass\nMenu');
        const menu=page.locator('.popup');
        assert(!await menu.isVisible());
        await page.getByRole('button',{name:'Choose finish'}).click();
        assert(await menu.isVisible());
        for(const layer of [fields.first(),fields.last(),menu])
          assert.notEqual(await layer.evaluate(el=>getComputedStyle(el).backdropFilter),'none');
        assert.equal(await fields.first().evaluate(el=>getComputedStyle(el).borderRadius),'10px');
        assert.equal(await menu.evaluate(el=>getComputedStyle(el).borderRadius),'18px');
        await menu.getByRole('button',{name:'Gold'}).click();
        await hasText('Meu \u00d3rbita / Gold');
        assert(!await menu.isVisible());
      }
      if (name==='native_dialog.mui') {
        await page.getByRole('button',{name:'Review changes'}).click();
        const dialog=page.getByRole('dialog');
        assert(await dialog.isVisible());
        assert.notEqual(await dialog.evaluate(el=>getComputedStyle(el).backdropFilter),'none');
        // Use layout dimensions, independent of the opening animation.
        assert(await dialog.evaluate(el=>Array.from(el.children).every(child=>
          child.offsetTop>0 && Math.abs(child.offsetLeft*2+child.offsetWidth-el.clientWidth)<=1)));
        await dialog.getByRole('button',{name:'Cancel'}).click();
        assert(!await dialog.isVisible());
      }
      if (name==='css_rest.mui') {
        const header=page.getByText('Sticky header');
        const top=(await header.boundingBox()).y;
        const before=await surfaces.screenshot();
        await wheel(120,360,90);
        assert.equal((await header.boundingBox()).y,top);
        assert(!before.equals(await surfaces.screenshot()));
        await wheel(80,100,360);
        await hasText('Rounded overflow clip');
      }
      if (name==='css_polish.mui') {
        const before=await surfaces.screenshot();
        await action('hover').hover();
        await page.waitForTimeout(300);
        assert(!before.equals(await surfaces.screenshot()));
        await page.getByRole('button').focus();
        await page.keyboard.press('Tab');
        await page.keyboard.type('Mocida');
        assert.equal(await page.getByRole('textbox').inputValue(),'Mocida');
      }
      if (name==='visual_fx.mui') {
        await page.waitForFunction(()=>[...document.querySelectorAll('#app span')].some(el=>
          el.textContent.startsWith('Any widget')&&getComputedStyle(el).color==='rgb(161, 161, 166)'),null,{timeout:3500});
      }
      if (name==='materials.mui'||name==='swift_stacks.mui') {
        await action('toggle').click({timeout:3000});
        await hasText(name==='materials.mui'?'Copper alloy':'Objects move freely');
        await action('slider').click({position:{x:7,y:14},timeout:3000});
        await hasText(name==='materials.mui'?'0 px':'0 %');
        await page.getByRole('slider').press('ArrowRight',{timeout:2000});
        await hasText(name==='materials.mui'?'1 px':'1 %');
        await page.getByRole('switch').press('Space',{timeout:2000});
        await hasText(name==='materials.mui'?'Blue titanium':'Objects snap');
      }
      const centered=async (caption,control,fraction=0.5)=>{
        const box=await control.boundingBox();
        const line=await page.getByText(caption,{exact:true}).boundingBox();
        assert(box&&line,caption+' missing');
        assert(Math.abs(line.x+line.width/2-box.x-box.width*fraction)<1,caption+' offset horizontally');
        assert(Math.abs(line.y+line.height/2-box.y-box.height/2)<1,caption+' offset vertically');
      };
      if (name==='glass.mui') {
        const before=await surfaces.screenshot();
        await page.getByRole('button',{name:'Vibrancy HUD',exact:true}).click({timeout:3000});
        assert(!before.equals(await surfaces.screenshot()));
        await page.getByRole('button',{name:'+',exact:true}).first().click({timeout:3000});
        await hasText('Blur preset: 3');
        await wheel(100,580,100);
        await page.getByRole('button',{name:'+',exact:true}).last().click({timeout:3000});
        await hasText('Noise preset: 2');
        const hud=page.getByRole('button',{name:'Vibrancy HUD',exact:true});
        const down=await hud.boundingBox();
        await centered('Vibrancy HUD',hud);
        await wheel(100,580,-100);
        assert((await hud.boundingBox()).y>down.y);
        await centered('Vibrancy HUD',hud);
        await wheel(100,580,100);
        assert.equal((await hud.boundingBox()).y,down.y);
        await centered('Vibrancy HUD',hud);
        await page.getByRole('button',{name:'Liquid Glass',exact:true}).click({timeout:3000});
      }
      if (name==='native_nacre.mui') {
        const sliders=page.getByRole('slider');
        assert.equal(await sliders.count(),4);
        for(const [i,feature] of ['morph override','morph clip','intersection','custom post'].entries()){
          const before=await surfaces.screenshot();
          await sliders.nth(i).press('End');
          await page.waitForTimeout(130);
          assert(!before.equals(await surfaces.screenshot()),'unchanged '+feature);
        }
      }
      if (name==='native_prism.mui') {
        const sliders=page.getByRole('slider');
        assert.equal(await sliders.count(),5);
        for(const i of [0,1,2,3,4,0]) {
          const before=await surfaces.screenshot();
          await sliders.nth(i).press(i===0&&await sliders.nth(0).inputValue()==='100'?'Home':'End');
          await page.waitForTimeout(120);
          assert(!before.equals(await surfaces.screenshot()),'unchanged lighting/alpha/post slider '+i);
        }
      }
      if (name==='native_shader.mui'||name==='native_rig.mui') {
        const before=await surfaces.screenshot();
        await page.getByRole('slider').click({position:{x:160,y:18},timeout:2500});
        await page.waitForTimeout(180);
        assert(!before.equals(await surfaces.screenshot()),'scene did not react to slider');
      }
      if (name==='native_composition.mui') {
        const before=await surfaces.screenshot();
        await page.waitForTimeout(420);
        assert(!before.equals(await surfaces.screenshot()),'animation stalled');
        await page.getByRole('switch').click({timeout:3000});
        await page.waitForTimeout(400);
        const paused=await surfaces.screenshot();
        await page.waitForTimeout(260);
        assert(paused.equals(await surfaces.screenshot()),'animation did not pause');
      }
      if (name==='native_liquid_controls.mui') {
        const slider=key=>page.getByRole('slider',{name:key,exact:true});
        const choose=key=>page.getByRole('button',{name:key,exact:true});
        const segments=page.locator('[data-action=segments]');
        await centered('Retângulo',segments,1/6);
        await centered('Cápsula',segments,3/6);
        await centered('Círculo',segments,5/6);
        await centered('Restaurar',choose('Restaurar'));
        const first=await surfaces.screenshot();
        // Only compare the center of the alloy, with no mouse input. A
        // blinking caret or a label update must not count as liquid motion.
        await page.waitForTimeout(410);
        const later=await surfaces.screenshot();
        const changed=await page.evaluate(async pair=>{
          const frames=await Promise.all(pair.map(async png=>{
            const image=await createImageBitmap(await (await fetch('data:image/png;base64,'+png)).blob());
            const ctx=new OffscreenCanvas(280,90).getContext('2d');
            ctx.drawImage(image,-180,-180);
            image.close();
            return ctx.getImageData(0,0,280,90).data;
          }));
          let moved=0;
          for(let i=1;i<frames[0].length;i+=4)
            if(Math.abs(frames[0][i]-frames[1][i])>10) moved++;
          return moved;
        },[first,later].map(b=>b.toString('base64')));
        assert(changed>2500,'metal stayed still without pointer input: '+changed);
        await segments.press('End');
        assert.equal(await segments.getAttribute('aria-valuenow'),'2');
        await page.waitForTimeout(390);
        assert(!first.equals(await surfaces.screenshot()),'missing shape transition');
        await choose('Gold').press('Enter');
        await hasText('Gold');
        await slider('polish').press('Home');
        assert.equal(await slider('polish').getAttribute('aria-valuenow'),'0');
        await page.getByRole('radio',{name:'Vidro'}).click();
        assert.equal(await page.getByRole('radio',{name:'Vidro'}).getAttribute('aria-checked'),'true');
        await page.getByRole('checkbox').click();
        await page.getByRole('switch').click();
        assert.equal(await page.getByRole('switch').getAttribute('aria-checked'),'false');
        await page.getByRole('textbox').fill('Mar');
        await hasText('Mar');
        await choose('Restaurar').click();
        assert.equal(await slider('polish').getAttribute('aria-valuenow'),'86');
      }
      if (name==='native_surface_lab.mui') {
        const sliders=page.getByRole('slider');
        assert.equal(await sliders.count(),12);
        for (const preset of ['Gold','Rose','Gunmetal','Chrome']) {
          await page.getByRole('button',{name:preset,exact:true}).click({timeout:3000});
          await hasText('Liga selecionada: '+preset);
        }
        for (const [button,mode] of [['Claro','clear'],['Sem vidro','identity'],['Regular','regular'],
            ['Círculo','circle'],['Cápsula','capsule'],['Arredondada','rounded']]) {
          await page.getByRole('button',{name:button,exact:true}).click({timeout:3000});
          await hasText(mode);
        }
        for (let i=0;i<12;i++) {
          const text=await page.locator('#app').innerText();
          await sliders.nth(i).press('ArrowLeft',{timeout:2000});
          assert.notEqual(await page.locator('#app').innerText(),text,'slider '+i);
        }
      }
      if (['material_workbench.mui','material_interaction.mui','native_surface_lab.mui','native_composition.mui'].includes(name)) {
        if (name==='material_workbench.mui') {
          await page.getByRole('button',{name:'Gold',exact:true}).click({timeout:3000});
          await hasText('Active alloy: Gold');
        }
        for (const lens of await action('drag').all()) {
          const b=await lens.boundingBox();
          const before=await surfaces.screenshot();
          await page.mouse.move(b.x+10,b.y+10);
          await page.mouse.down();
          await page.mouse.move(b.x+80,b.y+30,{steps:3});
          await page.mouse.up();
          assert.equal((await lens.boundingBox()).x,b.x+70);
          assert(!before.equals(await surfaces.screenshot()));
        }
      }
      if (name==='native_multi_scene.mui') {
        assert.equal(await surfaces.count(),2);
        const before=await Promise.all((await surfaces.all()).map(el=>el.screenshot()));
        await page.getByRole('button').click({timeout:2500});
        for (const [i,el] of (await surfaces.all()).entries())
          assert(!before[i].equals(await el.screenshot()),'zoom ignored on surface '+i);
      }
      if (name==='native_gpu_studio.mui') {
        assert.equal(await surfaces.count(),2);
        const before=await Promise.all((await surfaces.all()).map(el=>el.screenshot()));
        await page.getByRole('slider').press('ArrowRight');
        assert((await page.locator('#app').innerText()).includes('1°'));
        for (const [i,el] of (await surfaces.all()).entries()) assert(!before[i].equals(await el.screenshot()),'stationary surface '+i);
        await page.getByRole('button').click();
        assert((await page.locator('#app').innerText()).includes('0°'));
        await page.setViewportSize({width:410,height:750});
        await page.waitForFunction(()=>document.querySelector('canvas.control').width===370,null,{timeout:3000});
        await page.setViewportSize({width:820,height:760});
      }
      if (name==='counter.mui') {
        const plus=page.getByRole('button',{name:'+',exact:true});
        for (let i=0;i<11;i++) await plus.click({timeout:2000});
        assert((await page.locator('#app').innerText()).includes("That's a lot!"));
      }
      if (name==='native_moving_glass.mui') {
        const glass=page.locator('canvas.glass');
        const box=await glass.boundingBox();
        const before=await glass.screenshot();
        await page.mouse.move(box.x+30,box.y+25);
        await page.mouse.down();
        await page.mouse.move(box.x+90,box.y+35,{steps:5});
        await page.mouse.up();
        assert((await glass.boundingBox()).x>box.x+30);
        assert(!before.equals(await glass.screenshot()));
      }
      if (name==='native_gestures.mui') {
        await page.mouse.click(70+162,126);
        assert((await page.locator('#app').innerText()).includes('Taps: 1 at 70, 126'));
      }
    } catch(e) {failures.push([name,e.message.slice(0,250)]);}
  }
  console.log('WebGPU fixtures',samples.length,failures);
  assert.deepEqual(failures,[]);
  await page.close();
}

server.listen(0,'127.0.0.1',async () => {
  let browser;
  try {
    const options = process.env.CHROMIUM_PATH ? {executablePath: process.env.CHROMIUM_PATH}
      : process.platform==='win32' ? {channel:'msedge'} : {};
    browser = await chromium.launch({...options, headless:true});
    await check(browser,false);
    await check(browser,true);
    await fixtures(browser);
  } catch(error) {
    console.error(error);
    process.exitCode = 1;
  } finally {
    if (browser) await browser.close();
    server.close();
  }
});
