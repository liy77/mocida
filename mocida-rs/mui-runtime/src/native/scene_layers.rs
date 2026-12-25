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
            for n in &root.children {
                if let Node::Element(e) = n {
                    Self::collect(e, form, layers)?;
                }
            }
        }
        Ok(())
    }
    pub(super) fn draw(
        layers: &mut [Layer],
        el: &Element,
        r: Rect,
        frame: &mut Frame,
        clip: Rect,
        opacity: f32,
    ) -> Result<bool, String> {
        let layer = layers
            .iter_mut()
            .find(|l| l.element == el as *const _ as usize)
            .ok_or("dynamic scene topology is not supported")?;
        let w = r.w.round().clamp(1., 4096.) as usize;
        let h = r.h.round().clamp(1., 4096.) as usize;
        layer.size = [w, h];
        let (data, moving): (&[u32], bool) = match &mut layer.backend {
            #[cfg(feature = "native-scene3d")]
            Backend::Desktop(scene) => scene.read(w as u32, h as u32)?,
            #[cfg(feature = "webgpu")]
            Backend::Browser { pixels, .. } => {
                pixels.resize(w * h, 0);
                (pixels, false)
            }
        };
        frame.blit(r, clip, data, w, h, opacity);
        Ok(moving)
    }
}
#[cfg(feature = "webgpu")]
impl Form<'_> {
    pub(in crate::native) fn web_layers(&self) -> Vec<serde_json::Value> {
        let Some(c) = &self.composed else {
            return vec![];
        };
        c.state.layers.iter().filter_map(|layer|{
            match &layer.backend{
                Backend::Browser{scene,pixels,canvas}=>{
                    let [w,h]=layer.size;
                    Some(serde_json::json!({"scene":scene.as_ref().map(|s|s.web_packet().1),"canvas":canvas.as_ref().map(|id|serde_json::json!({"id":id})),"w":w,"h":h,"target":pixels.as_ptr() as usize}))
                }
                #[cfg(feature="native-scene3d")]
                _=>None,
            }
        }).collect()
    }
    pub(in crate::native) fn advance_layers(&mut self) -> Result<(), &'static str> {
        if let Some(c) = &mut self.composed {
            for layer in &mut c.state.layers {
                match &mut layer.backend {
                    Backend::Browser { scene, .. } => {
                        if let Some(scene) = scene {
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
