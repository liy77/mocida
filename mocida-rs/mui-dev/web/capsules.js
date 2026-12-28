// The home page and example list use the same compiled view as the playground.
export function previewCapsules(root) {
  if (!root) return;
  const placeholder = root.firstElementChild;
  const target = document.createElement('div');
  const scale = () => { target.style.transform = 'scale(' + root.clientWidth / 393 + ')'; };
  const observer = new ResizeObserver(scale);
  let revision = 0, view;
  new IntersectionObserver(async ([entry]) => {
    const ticket = ++revision;
    if (!entry.isIntersecting) {
      observer.disconnect();
      view?.destroy();
      view = null;
      target.remove();
      placeholder.hidden = false;
      return;
    }
    try {
      const [{mount}, response] = await Promise.all([
        import('./host.js'),
        fetch(new URL('./native_glass_capsules.mui', import.meta.url))
      ]);
      if (!response.ok) throw Error('Capsules: HTTP ' + response.status);
      const source = await response.text();
      if (ticket !== revision) return;
      const frame = document.createElement('div');
      target.replaceChildren(frame);
      root.append(target);
      scale();
      observer.observe(root);
      const next = await mount(frame, source);
      if (ticket !== revision) { next.destroy(); return; }
      view = next;
      placeholder.hidden = true;
    } catch (error) {
      if (ticket !== revision) return;
      observer.disconnect();
      target.remove();
      console.error(error);
    }
  }).observe(root);
}
