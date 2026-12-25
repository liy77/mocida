//! A single top-leading caption and scene share one OS Canvas. Unadorned
//! scenes retain the direct swapchain path without a synchronous readback.
use super::super::{
    canvases, containers, metric, names_read, plain_label, render_label, Binding, CanvasPainter,
    Form,
};
use super::*;

extern "C" {
    fn UINative3D_Create(api: i32) -> *mut c_void;
    fn UINative3D_Render(
        renderer: *mut c_void,
        camera: *const Camera,
        width: u32,
        height: u32,
        clear: *const u8,
        pixels: *mut u8,
        bytes: usize,
    ) -> i32;
}

pub(in crate::native) struct Overlay {
    scene: Scene,
    pixels: Vec<u32>,
    label: Option<Expr>,
    text: String,
    size: f32,
    ink: u32,
}

impl Drop for Overlay {
    fn drop(&mut self) {
        if !self.scene.context.is_null() {
            unsafe { UINative3D_Destroy(self.scene.context) };
        }
    }
}

impl Overlay {
    pub(in crate::native) fn layer(scene: Scene) -> Self {
        Self {
            scene,
            pixels: Vec::new(),
            label: None,
            text: String::new(),
            size: 0.,
            ink: 0,
        }
    }
    pub(in crate::native) fn read(&mut self, w: u32, h: u32) -> Result<(&[u32], bool), String> {
        if self.scene.context.is_null() {
            self.prepare(w, h, false)?;
        } else {
            self.frame(w, h)?;
        }
        Ok((&self.pixels, self.scene.moving()))
    }
    pub(in crate::native) fn update(&mut self, env: &Env) -> Result<(), &'static str> {
        let Some(label) = &self.label else {
            return Ok(());
        };
        self.text = render_label(label, env);
        if self.text.len() > 65535 || self.text.contains(['\r', '\n', '\0']) {
            return Err("invalid scene caption");
        }
        Ok(())
    }

    fn frame(&mut self, w: u32, h: u32) -> Result<(), String> {
        if !(1..=4096).contains(&w) || !(1..=4096).contains(&h) {
            return Err("native scene overlays require 1..4096 points per side".into());
        }
        let scene = &mut self.scene;
        scene.advance()?;
        let camera = scene.camera.get();
        if scene.last_frame == Some((w, h, camera)) {
            return Ok(());
        }
        if let Some(scale) = &scene.zoom_per_dip_height {
            if unsafe { UINative3D_Set25DScale(scene.context, scale.get() * h as f32) } == 0 {
                return Err(driver_error());
            }
        }
        self.pixels.resize((w * h) as usize, 0);
        if unsafe {
            UINative3D_Render(
                scene.context,
                &camera,
                w,
                h,
                scene.clear.as_ptr(),
                self.pixels.as_mut_ptr().cast(),
                self.pixels.len() * 4,
            )
        } == 0
        {
            return Err(driver_error());
        }
        // GPU readback is RGBA8. The native painters take opaque ARGB words.
        for word in &mut self.pixels {
            let [r, g, b, _] = word.to_ne_bytes();
            *word = u32::from_be_bytes([255, r, g, b]);
        }
        scene.last_frame = Some((w, h, camera));
        Ok(())
    }

    pub(in crate::native) fn prepare(&mut self, w: u32, h: u32, probe: bool) -> Result<(), String> {
        let (api, name) = match super::super::compiled_backend() {
            "win32" => (D3D12, "d3d12"),
            "appkit" => (METAL, "metal"),
            "gtk3" => (VULKAN, "vulkan"),
            _ => return Err("no graphics driver for native caption".into()),
        };
        self.scene.probe = probe;
        let renderer = unsafe { UINative3D_Create(api) };
        if upload_renderer(&mut self.scene, renderer, name, "canvas") == 0 {
            return Err(self.scene.error.take().unwrap_or_else(driver_error));
        }
        self.frame(w, h)
    }

    pub(in crate::native) fn paint(&mut self, p: &mut CanvasPainter<'_>) -> bool {
        let w = p.width().round() as u32;
        let h = p.height().round() as u32;
        let family = if cfg!(windows) { "Segoe UI" } else { "Sans" };
        self.frame(w, h).is_ok()
            && p.pixels(&self.pixels, w, h)
            && (self.text.is_empty()
                || p.draw_text(&self.text, family, self.size, 0., 0., self.ink))
    }
}

impl<'a> Form<'a> {
    // The OS host has one swapchain slot. Additional independent viewports
    // use the offscreen path so every camera can redraw without a window rebuild.
    pub(in crate::native) fn push_extra_scene(
        &mut self,
        el: &Element,
        x: i32,
        y: i32,
        available: i32,
    ) -> Result<i32, String> {
        if self.cameras.len() >= 8 {
            return Err("at most 8 GPU viewports per form".into());
        }
        let width = metric(el, "width", available, 1, available)?;
        let height = metric(el, "height", 240, 1, 4096)?;
        let (scene, camera) = Scene::parse(
            el,
            self.controls.len(),
            &self.integers,
            &self.env,
            &self.assets,
        )?;
        if scene.uses_shadow_map() {
            return Err("directional shadow maps require the direct primary Scene3D viewport, not extra or caption overlays".into());
        }
        let index = self.container(
            ffi::UINativeControl {
                kind: ffi::UI_NATIVE_CANVAS.0 as i32,
                minimum: if scene.dynamic() { 2 } else { 0 },
                x,
                y,
                width,
                height,
                ..Default::default()
            },
            containers::root_item(),
            Binding::None,
        )?;
        if find_prop(el, "width").is_some() {
            self.slots[index].fixed_width = Some(width);
        }
        self.min_width = self
            .min_width
            .max(2 * x + self.slots[index].fixed_width.unwrap_or(48));
        self.canvases.push(canvases::Entry::overlay(
            index,
            Overlay {
                scene,
                pixels: vec![],
                label: None,
                text: String::new(),
                size: 0.,
                ink: 0,
            },
        ));
        self.cameras.push(camera);
        Ok(height)
    }

    pub(in crate::native) fn push_scene_overlay(
        &mut self,
        el: &'a Element,
        x: i32,
        y: i32,
        width: i32,
    ) -> Result<i32, String> {
        only(el, &["height", "alignment"])?;
        let [Node::Element(viewport), Node::Element(text)] = el.children.as_slice() else {
            return Err("native scene overlay expects a scene followed by Text".into());
        };
        let height = metric(el, "height", 0, 1, 4096)?;
        if self.cameras.len() >= 8
            || width > 4096
            || height == 0
            || el.positional.is_some()
            || style::enum_member(el, "alignment").as_deref() != Some("topleading")
            || find_prop(viewport, "width").is_some()
            || metric(viewport, "height", 240, 1, 4096)? != height
            || text.name != "Text"
            || !text.children.is_empty()
        {
            return Err(
                "scene overlay requires matching heights, topLeading and one caption".into(),
            );
        }
        only(text, &["size", "color"])?;
        let label = text
            .positional
            .as_ref()
            .filter(|e| plain_label(e))
            .ok_or("invalid caption")?;
        if names_read(label)
            .iter()
            .any(|name| self.env.get(name).is_none())
        {
            return Err("unknown native caption signal".into());
        }
        let ink = u32::from_be_bytes(color(text, "color", [255; 4])?);
        let size = metric(text, "size", 15, 1, 512)? as f32;
        let (scene, camera) = Scene::parse(
            viewport,
            self.controls.len(),
            &self.integers,
            &self.env,
            &self.assets,
        )?;
        if scene.uses_shadow_map() {
            return Err("directional shadow maps require the direct primary Scene3D viewport, not extra or caption overlays".into());
        }
        let mut overlay = Overlay {
            scene,
            pixels: vec![],
            label: Some(label.clone()),
            text: String::new(),
            size,
            ink,
        };
        overlay.update(&self.env)?;
        let autoplay = overlay.scene.dynamic();
        let index = self.container(
            ffi::UINativeControl {
                kind: ffi::UI_NATIVE_CANVAS.0 as i32,
                minimum: if autoplay { 2 } else { 0 },
                x,
                y,
                width,
                height,
                ..Default::default()
            },
            containers::root_item(),
            Binding::None,
        )?;
        self.slots[index].depends_on = names_read(label);
        self.slots[index].label = Some(label);
        self.min_width = self.min_width.max(2 * x + 48);
        self.canvases.push(canvases::Entry::overlay(index, overlay));
        self.cameras.push(camera);
        Ok(height)
    }
}
