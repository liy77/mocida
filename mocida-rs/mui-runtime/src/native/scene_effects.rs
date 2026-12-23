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
    inputs: Vec<(usize, Param)>,
    materials: Vec<Material>,
    pub base: Vec<[f32; 12]>,
    faces: Vec<u32>,
    camera: Option<Camera>,
    pub trans_texture: Vec<bool>,
}
impl Default for Effects {
    fn default() -> Self {
        Self {
            enabled: false,
            post: false,
            passes: vec![],
            data: [0.; 120],
            attributes: vec![],
            opaque: 0,
            tree: vec![],
            casters: vec![],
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
            ],
        )?;
        if !el.children.is_empty() || el.positional.is_some() {
            return Err("invalid light declaration".into());
        }
        let casts =
            lighting::flag(el, "castsShadow", false)? || lighting::flag(el, "casts_shadow", false)?;
        if casts {
            self.data[117] += (1u32 << self.data[3] as u32) as f32;
        }
        let directional = matches!(el.name.as_str(), "DirectionalLight" | "DirLight");
        let spot = el.name == "SpotLight";
        let i = 16 + 12 * self.data[3] as usize;
        if i >= 112 {
            return Err("maximum eight dynamic lights".into());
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
        if self.data[117] == 0. {
            return Ok(());
        }
        for span in spans.iter().filter(|s| s.casts_shadow) {
            for ids in faces[span.indices.clone()].chunks_exact(3) {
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
            dirty |= self.data[*slot] != value;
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
                mat.previous = opacity;
                sort = true;
            }
        }
        if rebuild {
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
        if !sort {
            return Ok(dirty);
        }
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
