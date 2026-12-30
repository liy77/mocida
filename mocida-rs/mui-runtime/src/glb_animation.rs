//! Prepared glTF animation. Accessors are decoded at load time. Sampling only
//! updates node transforms, palettes and the selected vertex spans.
use super::*;
use gltf::animation::{util::ReadOutputs, Interpolation};
type Vec4 = [f32; 4];
#[derive(Clone, Copy)]
struct Transform {
    t: [f32; 3],
    q: Vec4,
    s: [f32; 3],
}
struct Track {
    node: usize,
    property: usize,
    mode: Interpolation,
    times: Vec<f32>,
    values: Vec<Vec4>,
}
struct Palette {
    joints: Vec<usize>,
    inverse: Vec<Matrix>,
    pose: Vec<Matrix>,
}
struct Segment {
    morph: Vec<Vec<[f32; 3]>>,
    node: usize,
    skin: Option<usize>,
    positions: Vec<[f32; 3]>,
    joints: Vec<[u16; 4]>,
    weights: Vec<Vec4>,
}
pub(crate) struct Clip {
    morph_weights: Vec<Vec<f32>>,
    pub(crate) override_weight: Option<(usize, f32)>,
    tracks: Vec<Track>,
    duration: f32,
    bind: Vec<Transform>,
    exact: Vec<Option<Matrix>>,
    order: Vec<(usize, Option<usize>)>,
    global: Vec<Matrix>,
    palettes: Vec<Palette>,
    segments: Vec<Segment>,
}
fn unit(q: Vec4) -> Vec4 {
    let len = q.iter().map(|v| v * v).sum::<f32>().sqrt();
    if len > 1e-8 {
        q.map(|v| v / len)
    } else {
        [0., 0., 0., 1.]
    }
}
impl Track {
    fn sample(&self, t: f32) -> Vec4 {
        let n = self.times.len();
        let i = self.times.partition_point(|x| *x <= t).saturating_sub(1);
        let cubic = self.mode == Interpolation::CubicSpline;
        let index = if cubic { 3 * i + 1 } else { i };
        let a = self.values[index];
        if i + 1 == n || t <= self.times[i] || self.mode == Interpolation::Step {
            return a;
        }
        let dt = self.times[i + 1] - self.times[i];
        let u = (t - self.times[i]) / dt;
        if cubic {
            let b = self.values[index + 3];
            let out = self.values[index + 1];
            let incoming = self.values[index + 2];
            return std::array::from_fn(|j| {
                (1. - u) * (1. - u) * ((1. + 2. * u) * a[j] + u * dt * out[j])
                    + u * u * ((3. - 2. * u) * b[j] - (1. - u) * dt * incoming[j])
            });
        }
        let mut b = self.values[i + 1];
        if self.property == 1 {
            let mut dot = (0..4).map(|j| a[j] * b[j]).sum::<f32>();
            if dot < 0. {
                dot = -dot;
                b = b.map(|x| -x);
            }
            if dot < 0.9995 {
                let theta = dot.acos();
                let w0 = ((1. - u) * theta).sin() / theta.sin();
                let w1 = (u * theta).sin() / theta.sin();
                return std::array::from_fn(|j| a[j] * w0 + b[j] * w1);
            }
        }
        std::array::from_fn(|j| a[j] * (1. - u) + b[j] * u)
    }
}
impl Clip {
    pub(crate) fn load(path: &Path, name: &str, part: &str) -> Result<(Model, Self), String> {
        let file = gltf::Gltf::open(path).map_err(|e| format!("GLB: {e}"))?;
        let blob = file
            .blob
            .as_deref()
            .ok_or("animation requires embedded binary")?;
        let doc = &file.document;
        let source = |b: gltf::Buffer<'_>| match b.source() {
            Source::Bin if b.length() <= blob.len() => Some(blob),
            _ => None,
        };
        let count = doc.nodes().count();
        if count == 0 || count > 4096 || doc.skins().count() > 256 {
            return Err("invalid rig size".into());
        }
        let anim = doc.animations().find(|a| {
            a.name() == Some(name) || a.name().is_none() && format!("clip{}", a.index()) == name
        });
        if !name.is_empty() && anim.is_none() {
            return Err(format!("missing GLB clip {name}"));
        }
        let mut morph_weights = vec![vec![]; count];
        for node in doc.nodes() {
            let Some(mesh) = node.mesh() else {
                continue;
            };
            let n = mesh
                .primitives()
                .next()
                .map_or(0, |p| p.morph_targets().count());
            if n > 64 || mesh.primitives().any(|p| p.morph_targets().count() != n) {
                return Err("inconsistent morph targets".into());
            }
            let weights = node
                .weights()
                .or_else(|| mesh.weights())
                .map(|v| v.to_vec())
                .unwrap_or_else(|| vec![0.; n]);
            if weights.len() != n || weights.iter().any(|v| !v.is_finite()) {
                return Err("invalid morph weights".into());
            }
            morph_weights[node.index()] = weights;
        }
        let mut tracks = Vec::new();
        let mut duration = 0f32;
        let mut budget = 1_000_000usize;
        let vector = |[x, y, z]: [f32; 3]| [x, y, z, 0.];
        for ch in anim.iter().flat_map(|a| a.channels()) {
            let reader = ch.reader(source);
            let mode = ch.sampler().interpolation();
            let node = ch.target().node().index();
            budget = budget
                .checked_sub(ch.sampler().output().count())
                .ok_or("clip too large")?;
            let times: Vec<_> = reader.read_inputs().ok_or("missing key times")?.collect();
            let (property, values): (usize, Vec<Vec4>) = match reader.read_outputs() {
                Some(ReadOutputs::Translations(v)) => (0, v.map(vector).collect()),
                Some(ReadOutputs::Rotations(v)) => (
                    1,
                    v.into_f32()
                        .map(|q| {
                            if mode == Interpolation::CubicSpline {
                                q
                            } else {
                                unit(q)
                            }
                        })
                        .collect(),
                ),
                Some(ReadOutputs::Scales(v)) => (2, v.map(vector).collect()),
                Some(ReadOutputs::MorphTargetWeights(weights)) => {
                    let n = morph_weights[node].len();
                    let stride = if mode == Interpolation::CubicSpline {
                        3
                    } else {
                        1
                    };
                    let values = weights.into_f32().collect::<Vec<_>>();
                    if n == 0
                        || times.is_empty()
                        || values.len() != n * stride * times.len()
                        || values.iter().any(|v| !v.is_finite())
                        || times.iter().any(|v| !v.is_finite() || *v < 0.)
                        || times.windows(2).any(|w| w[0] >= w[1])
                    {
                        return Err("invalid morph animation".into());
                    }
                    duration = duration.max(*times.last().unwrap());
                    // glTF stores all target weights together, including
                    // each in/value/out group for cubic interpolation.
                    for i in 0..n {
                        tracks.push(Track {
                            node,
                            property: 3 + i,
                            mode,
                            times: times.clone(),
                            values: values.chunks_exact(n).map(|w| [w[i], 0., 0., 0.]).collect(),
                        });
                    }
                    continue;
                }
                None => return Err("invalid animation output".into()),
            };
            let stride = if mode == Interpolation::CubicSpline {
                3
            } else {
                1
            };
            if times.is_empty()
                || times.iter().any(|x| !x.is_finite() || *x < 0.)
                || times.windows(2).any(|w| w[1] <= w[0])
                || values.len() != times.len() * stride
                || values.iter().flatten().any(|v| !v.is_finite())
            {
                return Err("invalid animation track".into());
            }
            duration = duration.max(*times.last().unwrap());
            tracks.push(Track {
                node,
                property,
                mode,
                times,
                values,
            });
        }
        if !name.is_empty() && tracks.is_empty() {
            return Err("empty clip".into());
        }
        let mut bind = Vec::new();
        let mut exact = Vec::new();
        let mut parents = vec![None; count];
        for node in doc.nodes() {
            for child in node.children() {
                if parents[child.index()].replace(node.index()).is_some() {
                    return Err("duplicate GLB node parent".into());
                }
            }
            let (t, q, s) = node.transform().decomposed();
            bind.push(Transform { t, q, s });
            exact.push(Some(node.transform().matrix()));
        }
        for tr in &tracks {
            if tr.property < 3 {
                exact[tr.node] = None;
            }
        }
        let mut order = Vec::new();
        let mut seen = vec![false; count];
        for n in 0..count {
            let mut chain = Vec::new();
            let mut cur = Some(n);
            while let Some(i) = cur {
                if seen[i] {
                    break;
                }
                if chain.len() >= count {
                    return Err("cycle in GLB skeleton".into());
                }
                chain.push(i);
                cur = parents[i];
            }
            for i in chain.into_iter().rev() {
                seen[i] = true;
                order.push((i, parents[i]));
            }
        }
        let identity = trs_matrix([0.; 3], [0., 0., 0., 1.], [1.; 3]);
        let mut palettes = Vec::new();
        for skin in doc.skins() {
            let joints: Vec<_> = skin.joints().map(|n| n.index()).collect();
            if joints.is_empty() || joints.len() > 4096 {
                return Err("invalid joint count".into());
            }
            let inverse: Vec<_> = match skin.reader(source).read_inverse_bind_matrices() {
                Some(m) => m.collect(),
                None if skin.inverse_bind_matrices().is_none() => vec![identity; joints.len()],
                _ => return Err("invalid inverse bind matrices".into()),
            };
            if inverse.len() != joints.len()
                || inverse.iter().flatten().flatten().any(|n| !n.is_finite())
            {
                return Err("invalid bind palette".into());
            }
            palettes.push(Palette {
                pose: vec![identity; joints.len()],
                joints,
                inverse,
            });
        }
        let mut model = read_document(&file, "", 0., true).ok_or("empty animated GLB")?;
        let mut segments = Vec::new();
        for mesh in model.parts.iter_mut().filter(|p| p.matches(part)) {
            let joints = mesh.joints.take().unwrap_or_default();
            let mut weights = mesh.weights.take().unwrap_or_default();
            if let Some(k) = mesh.skin {
                if joints.len() != mesh.positions.len() || weights.len() != joints.len() {
                    return Err("missing JOINTS_0 or WEIGHTS_0".into());
                }
                for (js, ws) in joints.iter().zip(&mut weights) {
                    let total = ws.iter().sum::<f32>();
                    if !total.is_finite()
                        || total <= 0.
                        || ws.iter().any(|v| *v < 0.)
                        || js.iter().any(|j| *j as usize >= palettes[k].joints.len())
                    {
                        return Err("invalid GLB skin influences".into());
                    }
                    for v in ws {
                        *v /= total;
                    }
                }
            }
            segments.push(Segment {
                morph: std::mem::take(&mut mesh.morph),
                node: mesh.node,
                skin: mesh.skin,
                positions: mesh.positions.clone(),
                joints,
                weights,
            });
        }
        Ok((
            model,
            Self {
                tracks,
                morph_weights,
                override_weight: None,
                duration,
                bind,
                exact,
                order,
                global: vec![identity; count],
                palettes,
                segments,
            },
        ))
    }
    pub(crate) fn has_morph(&self, i: usize) -> bool {
        self.segments.iter().any(|s| s.morph.len() > i)
    }
    pub(crate) fn pose(&mut self, time: f32, repeat: bool, mut emit: impl FnMut([f32; 3])) {
        let t = if repeat && self.duration > 0. {
            time.rem_euclid(self.duration)
        } else {
            time.clamp(0., self.duration)
        };
        for track in &self.tracks {
            let v = track.sample(t);
            let tr = &mut self.bind[track.node];
            match track.property {
                0 => tr.t = [v[0], v[1], v[2]],
                1 => tr.q = unit(v),
                2 => tr.s = [v[0], v[1], v[2]],
                i => self.morph_weights[track.node][i - 3] = v[0],
            }
        }
        for &(i, parent) in &self.order {
            let tr = self.bind[i];
            let local = self.exact[i].unwrap_or_else(|| trs_matrix(tr.t, tr.q, tr.s));
            self.global[i] = parent.map_or(local, |p| mat4_mul(self.global[p], local));
        }
        for p in &mut self.palettes {
            for (j, &node) in p.joints.iter().enumerate() {
                p.pose[j] = mat4_mul(self.global[node], p.inverse[j]);
            }
        }
        for part in &self.segments {
            if part.skin.is_none() && part.morph.is_empty() {
                let m = self.global[part.node];
                // An affine matrix leaves w at one, so its points need no division.
                if m[0][3] == 0. && m[1][3] == 0. && m[2][3] == 0. && m[3][3] == 1. {
                    for &[x, y, z] in &part.positions {
                        emit(std::array::from_fn(|r| m[0][r] * x + m[1][r] * y + m[2][r] * z + m[3][r]));
                    }
                    continue;
                }
            }
            for (i, &base) in part.positions.iter().enumerate() {
                let mut point = base;
                for (target, deltas) in part.morph.iter().enumerate() {
                    let mut weight = self.morph_weights[part.node][target];
                    if let Some((index, value)) = self.override_weight {
                        if index == target {
                            weight = value;
                        }
                    }
                    if weight != 0. {
                        for (p, d) in point.iter_mut().zip(deltas[i]) {
                            *p += d * weight;
                        }
                    }
                }
                if let Some(skin) = part.skin {
                    let mut p = [0.; 3];
                    for k in 0..4 {
                        let weight = part.weights[i][k];
                        if weight == 0. {
                            continue;
                        }
                        let m = self.palettes[skin].pose[part.joints[i][k] as usize];
                        let mapped = mat4_transform_point(m, point);
                        for j in 0..3 {
                            p[j] += weight * mapped[j];
                        }
                    }
                    emit(p);
                } else {
                    emit(mat4_transform_point(self.global[part.node], point));
                }
            }
        }
    }
}

#[cfg(test)]
mod animation_tests {
    use super::*;

    #[test]
    fn morph_override_preserves_the_other_animated_weight() {
        let path =
            Path::new(env!("CARGO_MANIFEST_DIR")).join("../../mui/examples/assets/nacre.glb");
        let (_, mut clip) = Clip::load(&path, "Tide", "").unwrap();
        assert!(clip.has_morph(1));
        let mut points = vec![];
        clip.pose(1., false, |p| points.push(p));
        assert_eq!(clip.morph_weights[0], [0.5, 0.8]);
        clip.override_weight = Some((0, 0.));
        let mut overridden = vec![];
        clip.pose(1., false, |p| overridden.push(p));
        assert_ne!(points, overridden);
        let mut next = vec![];
        clip.pose(3., false, |p| next.push(p));
        assert_eq!(clip.morph_weights[0][1], -0.8);
        assert_ne!(overridden, next);
    }

    #[test]
    fn glide_deforms_vertices_and_repeat_wraps() {
        let path =
            Path::new(env!("CARGO_MANIFEST_DIR")).join("../../mui/examples/assets/manta.glb");
        let (_, mut clip) = Clip::load(&path, "Glide", "").unwrap();
        let duration = clip.duration;
        assert!(duration > 0. && !clip.palettes.is_empty());
        let mut sample = |t, repeat| {
            let mut points = vec![];
            clip.pose(t, repeat, |p| points.push(p));
            assert!(!points.is_empty() && points.iter().flatten().all(|v| v.is_finite()));
            points
        };
        let start = sample(0., false);
        assert_ne!(start, sample(duration / 4., false));
        assert_eq!(start, sample(duration, true));
        assert_eq!(sample(duration, false), sample(duration * 2., false));
        assert!(Clip::load(&path, "missing", "").is_err());
    }

    #[test]
    fn track_interpolation_respects_tangents_time_and_steps() {
        let mut track = Track {
            node: 0,
            property: 0,
            mode: Interpolation::Step,
            times: vec![0., 2.],
            values: vec![[0.; 4], [2.; 4]],
        };
        assert_eq!(track.sample(1.), [0.; 4]);
        assert_eq!(track.sample(2.), [2.; 4]);
        track.mode = Interpolation::Linear;
        assert_eq!(track.sample(1.), [1.; 4]);
        track.mode = Interpolation::CubicSpline;
        track.values = vec![[0.; 4], [0.; 4], [1.; 4], [0.; 4], [2.; 4], [0.; 4]];
        assert_eq!(track.sample(1.), [1.25; 4]);
    }
}
