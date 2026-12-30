//! Material stream, light uniforms and camera-dependent transparent draw order.
//! Layout shared with the SM5.1 and WGSL effects shaders. Integer signals
//! with a Signal suffix are percentages. Distances are in world units.
use super::*;

#[derive(Clone)]
struct Param {
    source: Rc<Cell<f32>>,
    scale: f32,
    lo: f32,
    hi: f32,
}
impl Param {
    fn value(&self) -> f32 {
        (self.source.get() * self.scale).clamp(self.lo, self.hi)
    }
}
fn param(
    el: &Element,
    key: &str,
    default: f32,
    lo: f32,
    hi: f32,
    env: &Env,
    tl: &mut motion::Timeline,
) -> Result<Param, String> {
    let pct = format!("{key}Signal");
    let percent = find_prop(el, &pct).is_some();
    if percent && find_prop(el, key).is_some() {
        return Err(format!("ambiguous {key}"));
    }
    let name = if percent { pct.as_str() } else { key };
    let scale = if percent { 0.01 } else { 1. };
    if let Some(PropValue::Expr(e)) = find_prop(el, name).map(|p| &p.value) {
        if let ExprKind::Ident(id) = &e.kind {
            let v = env
                .get(id)
                .and_then(|v| v.parse::<i32>().ok())
                .ok_or_else(|| format!("{name} requires a numeric signal"))?;
            let source = Rc::new(Cell::new(v as f32));
            tl.bindings.push((id.clone(), source.clone()));
            return Ok(Param {
                source,
                scale,
                lo,
                hi,
            });
        }
    }
    let v = number(el, name, default, hi.max(-lo) / scale)? * scale;
    if !(lo..=hi).contains(&v) {
        return Err(format!("invalid {name}"));
    }
    Ok(Param {
        source: Rc::new(Cell::new(v)),
        scale: 1.,
        lo,
        hi,
    })
}
struct Material {
    start: usize,
    end: usize,
    opacity: Param,
    previous: f32,
}
pub(super) struct Pass {
    pub fragment: Option<std::ffi::CString>,
    pub values: [f32; 12],
    inputs: Vec<Param>,
}
pub(super) struct Effects {
    pub passes: Vec<Pass>,
    pub enabled: bool,
    pub post: bool,
    pub data: [f32; 120],
    pub attributes: Vec<[f32; 12]>,
    pub opaque: usize,
    pub tree: Vec<[f32; 4]>,
    casters: Vec<[u32; 3]>,
    shadow_map: Option<shadow_map::Settings>,
    inputs: Vec<(usize, Param)>,
    materials: Vec<Material>,
    pub base: Vec<[f32; 12]>,
    faces: Vec<u32>,
    camera: Option<Camera>,
    pub trans_texture: Vec<bool>,
    /// Changes whenever indices, attributes or the shadow tree may have changed.
    pub layout: u32,
    /// No face is translucent, so moving vertices leaves the indices as they are.
    solid: bool,
}
impl Default for Effects {
    fn default() -> Self {
        Self {
            enabled: false,
            post: false,
            layout: 0,
            solid: false,
            passes: vec![],
            data: [0.; 120],
            attributes: vec![],
            opaque: 0,
            tree: vec![],
            casters: vec![],
            shadow_map: None,
            inputs: vec![],
            materials: vec![],
            base: vec![],
            faces: vec![],
            camera: None,
            trans_texture: vec![],
        }
    }
}
impl Effects {
    pub fn uses_shadow_map(&self) -> bool {
        self.shadow_map.is_some()
    }

    pub fn material(
        &mut self,
        el: &Element,
        env: &Env,
        tl: &mut motion::Timeline,
        count: usize,
        alpha: f32,
        glb: &[f32],
    ) -> Result<(), String> {
        let start = self.base.len();
        let cut = if lighting::flag(el, "alphaCutout", false)? {
            number(el, "alphaCutoff", 0.5, 1.)?
        } else {
            0.
        };
        let rough = number(el, "roughness", 0.52, 1.)?;
        let metal = number(el, "metallic", 0., 1.)?;
        if cut < 0. || rough < 0. || metal < 0. {
            return Err("negative surface parameter".into());
        }
        let opacity = param(el, "opacity", 1., 0., 1., env, tl)?;
        self.enabled |= alpha < 1.
            || glb.iter().any(|a| *a < 1.)
            || cut > 0.
            || opacity.value() != 1.
            || find_prop(el, "opacitySignal").is_some()
            || Rc::strong_count(&opacity.source) > 1;
        self.base.extend((0..count).map(|i| {
            [
                alpha * glb.get(i).copied().unwrap_or(1.),
                cut,
                rough,
                metal,
                0.,
                0.,
                0.,
                0.,
                0.,
                0.,
                0.,
                0.,
            ]
        }));
        self.materials.push(Material {
            start,
            end: start + count,
            opacity,
            previous: -1.,
        });
        Ok(())
    }
    pub fn light(
        &mut self,
        el: &Element,
        env: &Env,
        tl: &mut motion::Timeline,
    ) -> Result<(), String> {
        only(
            el,
            &[
                "x",
                "y",
                "z",
                "dx",
                "dy",
                "dz",
                "angle",
                "angle_deg",
                "radius",
                "color",
                "intensity",
                "intensitySignal",
                "enabled",
                "castsShadow",
                "casts_shadow",
                "shadowMap",
                "shadowMapSize",
                "shadowMapBias",
                "shadowMapRadius",
                "shadowMapStrength",
            ],
        )?;
        if !el.children.is_empty() || el.positional.is_some() {
            return Err("invalid light declaration".into());
        }
        let casts =
            lighting::flag(el, "castsShadow", false)? || lighting::flag(el, "casts_shadow", false)?;
        let directional = matches!(el.name.as_str(), "DirectionalLight" | "DirLight");
        let spot = el.name == "SpotLight";
        let light_index = self.data[3] as usize;
        let i = 16 + 12 * light_index;
        if i >= 112 {
            return Err("maximum eight dynamic lights".into());
        }
        let use_map = lighting::flag(el, "shadowMap", false)?;
        let map_props = [
            "shadowMapSize",
            "shadowMapBias",
            "shadowMapRadius",
            "shadowMapStrength",
        ];
        if !use_map && map_props.iter().any(|key| find_prop(el, key).is_some()) {
            return Err("shadow map parameters require shadowMap:true".into());
        }
        if use_map {
            if !directional || light_index != 0 {
                return Err("shadowMap requires the first declared DirectionalLight".into());
            }
            for key in ["castsShadow", "casts_shadow"] {
                if find_prop(el, key).is_some() && !lighting::flag(el, key, true)? {
                    return Err("shadowMap conflicts with castsShadow:false".into());
                }
            }
            let size = number(el, "shadowMapSize", 512., 2048.)?;
            let radius = number(el, "shadowMapRadius", 1., 3.)?;
            if size < 0. || size.fract() != 0. || radius < 0. || radius.fract() != 0. {
                return Err("shadowMapSize and shadowMapRadius require integer values".into());
            }
            let settings = shadow_map::Settings {
                size: size as usize,
                bias: number(el, "shadowMapBias", 0.001, 0.02)?,
                radius: radius as usize,
                strength: number(el, "shadowMapStrength", 1., 1.)?,
            };
            settings.validate()?;
            self.shadow_map = Some(settings);
        } else if casts {
            if self.shadow_map.is_some() {
                return Err(
                    "a directional shadow map cannot be combined with another shadow-casting light"
                        .into(),
                );
            }
            self.data[117] += (1u32 << light_index) as f32;
        }
        self.enabled = true;
        self.data[3] += 1.;
        let [r, g, b, _] = color(el, "color", [255; 4])?;
        let strength = if lighting::flag(el, "enabled", true)? {
            1. / 255.
        } else {
            0.
        };
        self.data[i + 4..i + 7].copy_from_slice(&[r, g, b].map(|x| x as f32 * strength));
        for (slot, key, d, lo, hi) in [
            (0, "x", 0., -1e6, 1e6),
            (1, "y", 0., -1e6, 1e6),
            (2, "z", 0., -1e6, 1e6),
            (3, "radius", 220., 0.001, 1e6),
            (7, "intensity", 1., 0., 100.),
            (8, "dx", 0., -1e5, 1e5),
            (9, "dy", -1., -1e5, 1e5),
            (10, "dz", 0., -1e5, 1e5),
        ] {
            if directional && slot < 4 {
                continue;
            }
            self.inputs
                .push((i + slot, param(el, key, d, lo, hi, env, tl)?));
        }
        if spot {
            let name = if find_prop(el, "angle").is_some() {
                "angle"
            } else {
                "angle_deg"
            };
            self.inputs
                .push((i + 11, param(el, name, 35., 0.1, 89.9, env, tl)?));
        }
        Ok(())
    }
    pub fn postprocess(
        &mut self,
        assets: &Assets,
        el: &Element,
        env: &Env,
        tl: &mut motion::Timeline,
    ) -> Result<(), String> {
        only(
            el,
            &[
                "fragment",
                "bloom",
                "bloomSignal",
                "threshold",
                "exposure",
                "exposureSignal",
                "toneMap",
                "vignette",
                "saturation",
                "contrast",
                "aberration",
                "ssao",
                "ssr",
                "focus",
                "dof",
                "dofSignal",
            ],
        )?;
        if self.passes.len() >= 64 || !el.children.is_empty() || el.positional.is_some() {
            return Err("expected at most 64 leaf PostProcess declarations".into());
        }
        self.enabled = true;
        self.post = true;
        let fragment = if find_prop(el, "fragment").is_some() {
            let src = token(el, "fragment").ok_or("expected literal post shader path")?;
            let path = motion::shader_path(&src, assets.browser)?;
            let file = assets.resolve_scene_asset(
                &path,
                if assets.browser { "wgsl" } else { "hlsl" },
                65536,
            )?;
            let src = std::fs::read_to_string(file).map_err(|_| "invalid post shader")?;
            if src.is_empty() {
                return Err("empty post shader".into());
            }
            Some(std::ffi::CString::new(src).map_err(|_| "NUL in post shader")?)
        } else {
            None
        };
        let mut inputs = vec![];
        for (key, d, hi) in [
            ("bloom", 0., 4.),
            ("threshold", 0.65, 1.),
            ("exposure", 1., 16.),
            ("toneMap", 0., 1.),
            ("vignette", 0., 1.),
            ("saturation", 1., 3.),
            ("contrast", 1., 3.),
            ("aberration", 0., 12.),
            ("ssao", 0., 2.),
            ("ssr", 0., 1.),
            ("focus", 250., 1e6),
            ("dof", 0., 12.),
        ] {
            inputs.push(param(el, key, d, 0., hi, env, tl)?);
        }
        self.passes.push(Pass {
            inputs,
            fragment,
            values: [0.; 12],
        });
        Ok(())
    }
    pub fn casters(&mut self, spans: &[lighting::Span], faces: &[u32]) -> Result<(), String> {
        if self.data[117] == 0. && self.shadow_map.is_none() {
            return Ok(());
        }
        for span in spans.iter().filter(|s| s.casts_shadow) {
            for ids in faces
                .get(span.indices.clone())
                .ok_or("invalid shadow caster span")?
                .chunks_exact(3)
            {
                if self.casters.len() >= 32768 {
                    return Err("dynamic shadow caster limit is 32768 triangles".into());
                }
                self.casters.push([ids[0], ids[1], ids[2]]);
            }
        }
        Ok(())
    }
    pub fn prepare(&mut self, faces: &[u32], perspective: bool) {
        if self.enabled {
            self.data[114] = if perspective { 1. } else { 0. };
            self.data[115] = if self.post { 1. } else { 0. };
            self.faces = faces.to_vec();
            self.attributes = self.base.clone();
        } else {
            *self = Self::default();
        }
    }
    /// The next update rebuilds indices and attributes.
    pub fn unsettle(&mut self) {
        self.solid = false;
        self.layout = self.layout.wrapping_add(1);
    }
    pub fn update(
        &mut self,
        c: Camera,
        vertices: &mut Vec<Vertex>,
        indices: &mut Vec<u32>,
        geometry: bool,
    ) -> Result<bool, String> {
        if !self.enabled {
            return Ok(false);
        }
        let mut rebuild = geometry || self.camera.is_none();
        let mut sort = geometry || self.camera != Some(c);
        self.camera = Some(c);
        self.data[..3].copy_from_slice(&[c.x, c.y, c.z]);
        self.data[112] = c.near;
        self.data[113] = c.far;
        let mut dirty = sort;
        for (slot, p) in &self.inputs {
            let value = p.value();
            let changed = self.data[*slot] != value;
            dirty |= changed;
            if self.shadow_map.is_some() && matches!(*slot, 24..=26) && changed {
                rebuild = true;
            }
            self.data[*slot] = value;
        }
        for pass in &mut self.passes {
            for (value, param) in pass.values.iter_mut().zip(&pass.inputs) {
                let n = param.value();
                dirty |= *value != n;
                *value = n;
            }
        }
        for mat in &mut self.materials {
            let opacity = mat.opacity.value();
            if opacity != mat.previous {
                for i in mat.start..mat.end {
                    self.attributes[i][0] = self.base[i][0] * opacity;
                }
                rebuild = true;
                self.solid = false;
                mat.previous = opacity;
                sort = true;
            }
        }
        if self.solid && self.casters.is_empty() && self.shadow_map.is_none() {
            return Ok(dirty);
        }
        if rebuild {
            self.layout = self.layout.wrapping_add(1);
            if let Some(settings) = self.shadow_map {
                let vertices = vertices
                    .get(..self.base.len())
                    .ok_or("shadow map base vertices unavailable")?;
                let positions = vertices.iter().map(|v| v.xyz).collect::<Vec<_>>();
                let mut faces = Vec::with_capacity(self.casters.len());
                for &triangle in &self.casters {
                    let mut invisible = true;
                    for id in triangle {
                        let material = self
                            .attributes
                            .get(id as usize)
                            .ok_or("shadow map caster outside material stream")?;
                        invisible &= material[0] == 0.;
                    }
                    if invisible {
                        continue;
                    }
                    // A single nearest-depth texel cannot represent alpha
                    // transmission or sample a masked albedo. Never silently
                    // substitute opaque shadows for these casters.
                    for id in triangle {
                        let material = &self.attributes[id as usize];
                        if material[0] != 1.
                            || material[1] != 0.
                            || self
                                .trans_texture
                                .get(id as usize)
                                .copied()
                                .unwrap_or(false)
                        {
                            return Err("shadow map casters must be opaque without cutout or translucent texture; use castsShadow:false on that mesh or BVH shadows".into());
                        }
                    }
                    faces.push(triangle);
                }
                let packet = shadow_map::build(
                    &positions,
                    &faces,
                    [self.data[24], self.data[25], self.data[26]],
                    settings,
                )?;
                self.tree = packet;
                self.data[116] = -(settings.size as f32);
                self.data[117] = 0.;
            } else {
                self.tree.clear();
                let mut faces = self
                    .casters
                    .iter()
                    .copied()
                    .filter(|t| self.attributes[t[0] as usize][0] > 0.)
                    .collect::<Vec<_>>();
                build_tree(&mut self.tree, &mut faces, vertices, &self.attributes);
                self.data[116] = self.tree.len() as f32;
                if self.tree.is_empty() {
                    self.tree.push([0.; 4]);
                }
            }
        }
        if !sort {
            return Ok(dirty);
        }
        self.layout = self.layout.wrapping_add(1);
        vertices.truncate(self.base.len());
        self.attributes.truncate(self.base.len());
        let mut blend = vec![false; vertices.len()];
        for mat in &self.materials {
            for i in mat.start..mat.end {
                let a = self.attributes[i];
                blend[i] = a[1] == 0.
                    && (a[0] < 1. || self.trans_texture.get(i).copied().unwrap_or(false));
            }
        }
        let mut translucent = vec![];
        indices.clear();
        for face in self.faces.chunks_exact(3) {
            if face.iter().any(|&i| blend[i as usize]) {
                translucent.push([face[0], face[1], face[2]]);
            } else {
                indices.extend_from_slice(face);
            }
        }
        self.opaque = indices.len();
        self.solid = translucent.is_empty();
        transparency::order(
            c,
            self.data[114] == 0.,
            vertices,
            &mut self.attributes,
            indices,
            translucent,
        )?;
        Ok(true)
    }
}

// Stackless depth-first BVH. Every record occupies three float4 rows.
// Branch A.w skips its entire subtree on a miss. A leaf stores origin
// and two edge vectors, with negative opacity marking the leaf.
fn build_tree(
    out: &mut Vec<[f32; 4]>,
    faces: &mut [[u32; 3]],
    vertices: &[Vertex],
    coefficients: &[[f32; 12]],
) {
    if faces.is_empty() {
        return;
    }
    if faces.len() == 1 {
        let [a, b, c] = faces[0].map(|i| vertices[i as usize].xyz);
        let edge = |p: [f32; 3]| [p[0] - a[0], p[1] - a[1], p[2] - a[2], 0.];
        let alpha = coefficients[faces[0][0] as usize][0];
        out.extend([[a[0], a[1], a[2], -alpha], edge(b), edge(c)]);
        return;
    }
    let mut lo = [f32::INFINITY; 4];
    let mut hi = [f32::NEG_INFINITY; 4];
    for &id in faces.iter().flatten() {
        for (i, v) in vertices[id as usize].xyz.into_iter().enumerate() {
            lo[i] = lo[i].min(v);
            hi[i] = hi[i].max(v);
        }
    }
    let axis = (0..3)
        .max_by(|&a, &b| (hi[a] - lo[a]).total_cmp(&(hi[b] - lo[b])))
        .unwrap();
    let center = |f: &[u32; 3]| {
        f.iter()
            .map(|&i| vertices[i as usize].xyz[axis])
            .sum::<f32>()
    };
    let k = faces.len() / 2;
    faces.select_nth_unstable_by(k, |a, b| center(a).total_cmp(&center(b)));
    let slot = out.len();
    hi[3] = 0.;
    out.extend([lo, hi, [0.; 4]]);
    let (l, r) = faces.split_at_mut(k);
    build_tree(out, l, vertices, coefficients);
    build_tree(out, r, vertices, coefficients);
    out[slot][3] = out.len() as f32;
}

#[cfg(test)]
mod tests {
    use super::*;
    fn vertex(z: f32) -> Vertex {
        Vertex {
            xyz: [0., 0., z],
            rgb: [1.; 3],
            uv: [0.; 2],
        }
    }
    #[test]
    fn opaque_then_back_to_front_when_camera_turns() {
        let mut vertices = vec![vertex(-10.), vertex(-20.), vertex(-30.)];
        let camera = Camera {
            x: 0.,
            y: 0.,
            z: 0.,
            yaw: 0.,
            pitch: 0.,
            fov: 60.,
            near: 1.,
            far: 1000.,
        };
        let source = Rc::new(Cell::new(0.5));
        let material = Material {
            start: 0,
            end: 2,
            opacity: Param {
                source: source.clone(),
                scale: 1.,
                lo: 0.,
                hi: 1.,
            },
            previous: -1.,
        };
        let mut fx = Effects {
            enabled: true,
            base: vec![[1., 0., 0., 0., 0., 0., 0., 0., 0., 0., 0., 0.]; 3],
            materials: vec![material],
            ..Default::default()
        };
        fx.prepare(&[0, 0, 0, 2, 2, 2, 1, 1, 1], true);
        let mut indices = vec![];
        assert!(fx
            .update(camera, &mut vertices, &mut indices, false)
            .unwrap());
        assert_eq!(fx.opaque, 3);
        assert_eq!(indices, [2, 2, 2, 1, 1, 1, 0, 0, 0]);
        assert!(!fx
            .update(camera, &mut vertices, &mut indices, false)
            .unwrap());
        fx.update(
            Camera {
                yaw: 180.,
                ..camera
            },
            &mut vertices,
            &mut indices,
            false,
        )
        .unwrap();
        assert_eq!(indices, [2, 2, 2, 0, 0, 0, 1, 1, 1]);
        source.set(1.);
        fx.update(camera, &mut vertices, &mut indices, false)
            .unwrap();
        assert_eq!(fx.opaque, 9);
    }
    #[test]
    fn parsed_directional_map_properties_and_incompatible_lights_fail_closed() {
        fn parsed_light(props: &str) -> Element {
            let doc = mui_syntax::parse(&format!("view Test() {{ {props} }}"));
            assert!(doc.errors.is_empty(), "{:?}", doc.errors);
            let Node::Element(el) = doc
                .views
                .into_iter()
                .next()
                .unwrap()
                .body
                .into_iter()
                .next()
                .unwrap()
            else {
                panic!("expected light element")
            };
            el
        }
        let env = Env::default();
        let mut timeline = motion::Timeline::default();
        let mut fx = Effects::default();
        fx.light(&parsed_light("DirectionalLight(dx: 0, dy: 1, dz: 0, castsShadow: true, shadowMap: true, shadowMapSize: 1024, shadowMapBias: 0.002, shadowMapRadius: 3, shadowMapStrength: 0.8)"), &env, &mut timeline).unwrap();
        let map = fx.shadow_map.unwrap();
        assert_eq!(map.size, 1024);
        assert_eq!(map.bias, 0.002);
        assert_eq!(map.radius, 3);
        assert_eq!(map.strength, 0.8);
        assert_eq!(fx.data[117], 0.);
        assert!(fx
            .light(&parsed_light("PointLight()"), &env, &mut timeline)
            .is_ok());
        assert!(fx
            .light(
                &parsed_light("PointLight(castsShadow:true)"),
                &env,
                &mut timeline
            )
            .is_err());
        assert!(fx
            .light(
                &parsed_light("DirectionalLight(shadowMap:true)"),
                &env,
                &mut timeline
            )
            .is_err());
        for bad in [
            "PointLight(shadowMap:true)",
            "DirectionalLight(shadowMap:true, castsShadow:false)",
            "DirectionalLight(shadowMapSize:512)",
            "DirectionalLight(shadowMap:true,shadowMapSize:300)",
            "DirectionalLight(shadowMap:true,shadowMapBias:0.03)",
            "DirectionalLight(shadowMap:true,shadowMapRadius:1.5)",
            "DirectionalLight(shadowMap:true,shadowMapStrength:2)",
        ] {
            assert!(
                Effects::default()
                    .light(&parsed_light(bad), &env, &mut timeline)
                    .is_err(),
                "{bad}"
            );
        }
    }

    #[test]
    fn browser_scene_rejects_directional_map_before_rendering() {
        let doc = mui_syntax::parse(
            r#"view Demo() { Scene3D(mode:"3d", shader:"hd2d", height:240) { Mesh3D(shape:"box",z:-100,scale:20) DirectionalLight(dy:1, shadowMap:true) } }"#,
        );
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let Node::Element(scene) = &doc.views[0].body[0] else {
            panic!("expected Scene3D")
        };
        let mut assets = Assets::default();
        assets.browser = true;
        let error = Scene::parse(scene, 0, &HashSet::new(), &Env::default(), &assets)
            .err()
            .expect("browser must refuse map");
        assert!(error.contains("Win32 D3D12"), "{error}");
    }

    #[test]
    fn shadow_map_collects_casters_without_ray_mask_and_rebuilds_on_light_direction_signal() {
        let mut vertices = vec![vertex(0.), vertex(0.), vertex(0.), vertex(2.)];
        vertices[0].xyz = [-1., -1., 0.];
        vertices[1].xyz = [1., -1., 0.];
        vertices[2].xyz = [0., 1., 0.];
        let source = Rc::new(Cell::new(0.));
        let mut fx = Effects {
            enabled: true,
            base: vec![[1., 0., 0.5, 0., 0., 0., 0., 0., 0., 0., 0., 0.]; 4],
            shadow_map: Some(shadow_map::Settings {
                size: 256,
                bias: 0.001,
                radius: 1,
                strength: 1.,
            }),
            inputs: vec![(
                24,
                Param {
                    source: source.clone(),
                    scale: 1.,
                    lo: -10.,
                    hi: 10.,
                },
            )],
            ..Default::default()
        };
        fx.data[3] = 1.;
        fx.data[26] = 1.;
        let faces = [0, 1, 2];
        fx.casters(
            &[lighting::Span {
                vertices: 0..3,
                indices: 0..3,
                plane: None,
                is_plane: false,
                casts_shadow: true,
            }],
            &faces,
        )
        .unwrap();
        assert_eq!(fx.casters.len(), 1);
        assert_eq!(fx.data[117], 0.);
        fx.prepare(&faces, true);
        let camera = Camera {
            x: 0.,
            y: 0.,
            z: 0.,
            yaw: 0.,
            pitch: 0.,
            fov: 60.,
            near: 1.,
            far: 1000.,
        };
        let mut indices = vec![];
        assert!(fx
            .update(camera, &mut vertices, &mut indices, false)
            .unwrap());
        assert_eq!(fx.data[116], -256.);
        assert_eq!(fx.tree.len(), 4 + 256 * 256 / 4);
        let before = fx.tree[2];
        assert!(!fx
            .update(camera, &mut vertices, &mut indices, false)
            .unwrap());
        source.set(1.);
        assert!(fx
            .update(camera, &mut vertices, &mut indices, false)
            .unwrap());
        assert_ne!(fx.tree[2], before);
        fx.attributes[0][0] = 0.5;
        assert!(fx
            .update(camera, &mut vertices, &mut indices, true)
            .unwrap_err()
            .contains("opaque"));
    }

    #[test]
    fn shadow_nodes_skip_subtrees_and_preserve_opacity() {
        let mut tree = vec![];
        let points = [vertex(-1.), vertex(2.), vertex(4.)];
        build_tree(
            &mut tree,
            &mut [[0, 1, 2], [1, 2, 0], [2, 0, 1]],
            &points,
            &[[0.6; 12]; 3],
        );
        assert_eq!(tree.len(), 15);
        assert_eq!(tree[0], [0., 0., -1., 15.]);
        assert_eq!(tree[1][2], 4.);
        let mut leaves = 0;
        for (i, n) in tree.chunks_exact(3).enumerate() {
            if n[0][3] < 0. {
                leaves += 1;
                assert_eq!(n[0][3], -0.6);
            } else {
                let next = n[0][3] as usize;
                assert!(next > 3 * i && next <= tree.len() && next % 3 == 0);
            }
        }
        assert_eq!(leaves, 3);
    }
}
