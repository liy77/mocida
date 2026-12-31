//! A scene occupies an ordinary rectangle in the composed layout. The
//! desktop renderer reads its offscreen target. The browser transfers only
//! completed frames into the current WASM slot, never a stale allocation.
use super::*;
enum Backend {
    #[cfg(feature = "native-scene3d")]
    Desktop(scene::overlay::Overlay),
    #[cfg(feature = "webgpu")]
    Browser {
        scene: Option<scene::Scene>,
        canvas: Option<String>,
        pixels: Vec<u32>,
        /// Where the scene is and what of it shows, in logical pixels.
        place: (Rect, Rect, f32),
        /// The browser shows the scene above the backing.
        lifted: bool,
        /// The scene rides the sheet of a Scroll.
        rides: bool,
    },
}
pub(super) struct Layer {
    element: usize,
    size: [usize; 2],
    backend: Backend,
}
impl Layer {
    pub(super) fn collect(
        root: &Element,
        form: &mut Form,
        layers: &mut Vec<Self>,
    ) -> Result<(), String> {
        if is_viewport(root) {
            if layers.len() >= 8 {
                return Err("too many scene layers".into());
            }
            if root.name == "Canvas" {
                if form.assets.browser {
                    #[cfg(feature = "webgpu")]
                    layers.push(Self {
                        element: root as *const _ as usize,
                        size: [0, 0],
                        backend: Backend::Browser {
                            scene: None,
                            canvas: crate::id_name(root),
                            pixels: vec![],
                            place: Default::default(),
                            lifted: false,
                            rides: false,
                        },
                    });
                }
                return Ok(());
            }
            let (scene, camera) =
                scene::Scene::parse(root, layers.len(), &form.integers, &form.env, &form.assets)?;
            if scene.uses_shadow_map() {
                return Err("directional shadow maps require the direct primary Scene3D viewport, not composed layers".into());
            }
            form.cameras.push(camera);
            let backend = if form.assets.browser {
                #[cfg(feature = "webgpu")]
                {
                    Backend::Browser {
                        scene: Some(scene),
                        canvas: None,
                        pixels: vec![],
                        place: Default::default(),
                        lifted: false,
                        rides: false,
                    }
                }
                #[cfg(not(feature = "webgpu"))]
                {
                    return Err("browser disabled".into());
                }
            } else {
                #[cfg(feature = "native-scene3d")]
                {
                    Backend::Desktop(scene::overlay::Overlay::layer(scene))
                }
                #[cfg(not(feature = "native-scene3d"))]
                {
                    return Err("native scene renderer disabled".into());
                }
            };
            layers.push(Self {
                element: root as *const _ as usize,
                size: [0, 0],
                backend,
            });
        } else {
            Self::collect_all(&root.children, form, layers)?;
        }
        Ok(())
    }
    /// Scenes inside either branch of an `if` are prepared once, so a page
    /// can show its scene only while it is open.
    fn collect_all(nodes: &[Node], form: &mut Form, layers: &mut Vec<Self>) -> Result<(), String> {
        for n in nodes {
            match n {
                Node::Element(e) => Self::collect(e, form, layers)?,
                Node::If { then, els, .. } => {
                    Self::collect_all(then, form, layers)?;
                    if let Some(els) = els {
                        Self::collect_all(els, form, layers)?;
                    }
                }
                _ => {}
            }
        }
        Ok(())
    }
    /// Forgets the size of layers that the next frame does not draw.
    pub(super) fn hide(layers: &mut [Layer]) {
        for layer in layers {
            layer.size = [0, 0];
            #[cfg(feature = "webgpu")]
            match &mut layer.backend {
                Backend::Browser { lifted, rides, .. } => (*lifted, *rides) = (false, false),
                #[cfg(feature = "native-scene3d")]
                _ => {}
            }
        }
    }
    /// Lets the browser show the scenes nothing lies over.
    #[cfg(feature = "webgpu")]
    pub(super) fn lift(layers: &mut [Layer], frame: &mut Frame) {
        let mut filled = false;
        for (i, at) in frame.lift_layers() {
            match &mut layers[i].backend {
                Backend::Browser { lifted, pixels, place, .. } => match at {
                    Err(at) => filled |= frame.fill_layer(at, pixels),
                    Ok(shown) => {
                        *lifted = true;
                        place.1 = shown;
                    }
                },
                #[cfg(feature = "native-scene3d")]
                _ => {}
            }
        }
        if filled {
            frame.redraw_filled();
        }
    }
    /// Lets the browser show the scenes of a sheet that begins `top` down the content. False
    /// when one of them is covered.
    #[cfg(feature = "webgpu")]
    pub(super) fn lift_on_sheet(layers: &mut [Layer], frame: &mut Frame, top: f32) -> bool {
        let lifted = frame.lift_layers();
        if lifted.iter().any(|(_, at)| at.is_err()) {
            return false;
        }
        for (i, at) in lifted {
            match (&mut layers[i].backend, at) {
                (Backend::Browser { lifted, rides, place, .. }, Ok(shown)) => {
                    *lifted = true;
                    *rides = true;
                    *place = (place.0.offset(0., top), shown.offset(0., top), place.2);
                }
                #[allow(unreachable_patterns)]
                _ => {}
            }
        }
        true
    }
    pub(super) fn draw(
        layers: &mut [Layer],
        el: &Element,
        r: Rect,
        frame: &mut Frame,
        clip: Rect,
        opacity: f32,
    ) -> Result<bool, String> {
        let index = layers
            .iter()
            .position(|l| l.element == el as *const _ as usize)
            .ok_or("dynamic scene topology is not supported")?;
        let layer = &mut layers[index];
        let shown = r.intersection(clip);
        if shown.w <= 0. || shown.h <= 0. {
            return Ok(false);
        }
        // Browser scenes render at the backing scale; canvas painters keep logical pixels.
        let density = match &layer.backend {
            #[cfg(feature = "webgpu")]
            Backend::Browser { scene: Some(_), .. } => frame.scale,
            #[allow(unreachable_patterns)]
            _ => 1.,
        };
        let w = (r.w * density).round().clamp(1., 4096.) as usize;
        let h = (r.h * density).round().clamp(1., 4096.) as usize;
        layer.size = [w, h];
        #[cfg(feature = "webgpu")]
        if frame.lifts {
            if let Backend::Browser { scene: Some(_), pixels, place, .. } = &mut layer.backend {
                pixels.resize(w * h, 0);
                *place = (r, shown, opacity);
                // The pixels are only copied if the scene has to stay in the backing.
                frame.layer_placeholder(index, r, clip, pixels, w, h, opacity);
                return Ok(false);
            }
        }
        let (data, moving): (&[u32], bool) = match &mut layer.backend {
            #[cfg(feature = "native-scene3d")]
            Backend::Desktop(scene) => scene.read(w as u32, h as u32)?,
            #[cfg(feature = "webgpu")]
            Backend::Browser { pixels, place, .. } => {
                pixels.resize(w * h, 0);
                *place = (r, shown, opacity);
                (pixels, false)
            }
        };
        frame.blit(r, clip, data, w, h, opacity);
        Ok(moving)
    }
}
#[cfg(feature = "webgpu")]
impl Form<'_> {
    #[cfg(test)]
    pub(in crate::native) fn web_layers(&self) -> Vec<serde_json::Value> {
        self.web_layers_since(None)
    }
    /// As `web_layers`, leaving out the effects `sent` says the browser holds.
    pub(in crate::native) fn web_layers_since(&self, mut sent: Option<&mut Vec<Option<([u32; 12], bool)>>>) -> Vec<serde_json::Value> {
        let Some(c) = &self.composed else {
            return vec![];
        };
        let mut at = 0;
        c.state.layers.iter().filter_map(|layer|{
            match &layer.backend{
                Backend::Browser{scene,pixels,canvas,place,lifted,rides}=>{
                    let [w,h]=layer.size;
                    let packet = scene.as_ref().map(|s| {
                        let hidden = w == 0 || h == 0;
                        let mut fresh = true;
                        if let Some(sent) = sent.as_deref_mut() {
                            if sent.len() <= at {
                                sent.resize(at + 1, None);
                            }
                            let key = (s.web_key(), hidden);
                            let was = sent[at].replace(key);
                            if was == Some(key) {
                                return serde_json::Value::Bool(true);
                            }
                            fresh = s.effects_key().is_none() || was.is_none_or(|k| k.0[0] != key.0[0] || k.0[2] != key.0[2] || k.0[4..] != key.0[4..]);
                        }
                        let mut p = s.web_packet_with(fresh).1;
                        if hidden { p["moving"] = false.into(); }
                        p
                    });
                    at += 1;
                    let (r, c, opacity) = *place;
                    let above = lifted.then(|| serde_json::json!([r.x, r.y, r.w, r.h, c.x, c.y, c.w, c.h, opacity]));
                    let mut out = serde_json::json!({"canvas":canvas.as_ref().map(|id|serde_json::json!({"id":id})),"w":w,"h":h,"target":pixels.as_ptr() as usize,"above":above});
                    if *rides { out["ride"] = true.into(); }
                    out["scene"] = packet.unwrap_or_default();
                    Some(out)
                }
                #[cfg(feature="native-scene3d")]
                _=>None,
            }
        }).collect()
    }
    /// Brings the scenes up to date with the signals after an event. Running
    /// animations wait for their own clock.
    pub(in crate::native) fn settle_layers(&mut self) -> Result<(), &'static str> {
        if let Some(c) = &mut self.composed {
            for layer in &mut c.state.layers {
                if layer.size == [0, 0] {
                    continue;
                }
                match &mut layer.backend {
                    Backend::Browser { scene: Some(scene), .. } if !scene.moving() => {
                        scene.advance().map_err(|_| "invalid layer animation")?
                    }
                    _ => {}
                }
            }
        }
        Ok(())
    }
    pub(in crate::native) fn advance_layers(&mut self) -> Result<(), &'static str> {
        if let Some(c) = &mut self.composed {
            for layer in &mut c.state.layers {
                let shown = layer.size != [0, 0];
                match &mut layer.backend {
                    Backend::Browser { scene, .. } => {
                        if let Some(scene) = scene.as_mut().filter(|_| shown) {
                            scene.advance().map_err(|_| "invalid layer animation")?
                        }
                    }
                    #[cfg(feature = "native-scene3d")]
                    _ => {}
                }
            }
        }
        Ok(())
    }
}
