//! Retained unlit glTF poses. Asset bytes and accessors are read at import;
//! per-frame evaluation uses bounded node, track, palette and vertex arrays.

use super::{identity, transform, validate_accessor, Matrix};
use gltf::accessor::{DataType, Dimensions};
use gltf::animation::{util::ReadOutputs, Interpolation, Property};
use gltf::mesh::Semantic;
use gltf::scene::Transform;
use std::borrow::Cow;
use std::cell::RefCell;
use std::collections::{HashMap, HashSet};

const MAX_CLIPS: usize = 32;
const MAX_TRACKS_PER_CLIP: usize = 512;
const MAX_KEYS: usize = 250_000;
const MAX_SKINS: usize = 16;
const MAX_JOINTS: usize = 128;
const MAX_TIME: f32 = 36_000.;
const MAX_COMPONENT: f32 = 1e6;

type Vec3 = [f32; 3];
type Vec4 = [f32; 4];
type Buffers<'a> = [Cow<'a, [u8]>];

#[derive(Clone, Copy, Debug)]
pub(super) enum Local {
    Matrix(Matrix),
    Trs {
        translation: Vec3,
        rotation: Vec4,
        scale: Vec3,
    },
}

impl Local {
    pub(super) fn at_node(node: &gltf::Node<'_>) -> Result<Self, String> {
        match node.transform() {
            Transform::Matrix { matrix } => Ok(Self::Matrix(affine(matrix)?)),
            Transform::Decomposed {
                translation,
                rotation,
                scale,
            } => {
                if !bounded(&translation) || !bounded(&scale) {
                    return Err(
                        "native glTF needs finite bounded node translation and scale".into(),
                    );
                }
                Ok(Self::Trs {
                    translation,
                    rotation: unit_quaternion(rotation)?,
                    scale,
                })
            }
        }
    }

    pub(super) fn matrix(self) -> Matrix {
        match self {
            Self::Matrix(matrix) => matrix,
            Self::Trs {
                translation,
                rotation,
                scale,
            } => Transform::Decomposed {
                translation,
                rotation,
                scale,
            }
            .matrix(),
        }
    }
}

#[derive(Debug)]
pub(super) struct Node {
    pub index: usize,
    pub parent: Option<usize>,
    pub local: Local,
}

fn bounded(values: &[f32]) -> bool {
    values
        .iter()
        .all(|x| (-MAX_COMPONENT..=MAX_COMPONENT).contains(x))
}

fn affine(mut matrix: Matrix) -> Result<Matrix, String> {
    if matrix.iter().flatten().any(|x| !x.is_finite())
        || matrix
            .iter()
            .zip([0., 0., 0., 1.])
            .any(|(col, expected)| (col[3] - expected).abs() > 1e-5)
    {
        return Err("native glTF needs finite affine node and inverse-bind matrices".into());
    }
    for (column, expected) in matrix.iter_mut().zip([0., 0., 0., 1.]) {
        column[3] = expected;
    }
    Ok(matrix)
}

pub(super) fn concatenate(parent: Matrix, local: Matrix) -> Result<Matrix, String> {
    affine(local.map(|column| transform(parent, column)))
}

#[derive(Debug)]
pub(super) struct Skin {
    joints: Vec<usize>,
    inverse_bind: Vec<Matrix>,
}

impl Skin {
    pub(super) fn load<'a>(
        skin: &'a gltf::Skin<'a>,
        buffers: &Buffers<'_>,
    ) -> Result<Self, String> {
        let joints = skin
            .joints()
            .take(MAX_JOINTS + 1)
            .map(|node| node.index())
            .collect::<Vec<_>>();
        if !(1..=MAX_JOINTS).contains(&joints.len()) {
            return Err("native glTF skin must have 1 to 128 joints".into());
        }
        if joints.iter().collect::<HashSet<_>>().len() != joints.len() {
            return Err("native glTF skin must have distinct joints".into());
        }
        let inverse_bind = if let Some(accessor) = skin.inverse_bind_matrices() {
            if accessor.data_type() != DataType::F32
                || accessor.dimensions() != Dimensions::Mat4
                || accessor.normalized()
                || accessor.count() != joints.len()
            {
                return Err("native glTF inverse bind requires one float MAT4 per joint".into());
            }
            validate_accessor(&accessor)?;
            let reader = skin.reader(|buffer| buffers.get(buffer.index()).map(AsRef::as_ref));
            let matrices = reader
                .read_inverse_bind_matrices()
                .ok_or("cannot read native glTF inverse-bind matrices")?
                .map(affine)
                .collect::<Result<Vec<_>, _>>()?;
            if matrices.len() != joints.len() {
                return Err("native glTF inverse bind requires one matrix per joint".into());
            }
            matrices
        } else {
            vec![identity(); joints.len()]
        };
        Ok(Self {
            joints,
            inverse_bind,
        })
    }

    pub(super) fn joint_count(&self) -> usize {
        self.joints.len()
    }
}

#[derive(Debug)]
pub(super) struct Influence {
    pub joints: [u16; 4],
    pub weights: [f32; 4],
}

pub(super) fn influences(
    primitive: &gltf::Primitive<'_>,
    buffers: &Buffers<'_>,
    vertices: usize,
    skin_joints: Option<usize>,
) -> Result<Vec<Influence>, String> {
    let joint = primitive.get(&Semantic::Joints(0));
    let weight = primitive.get(&Semantic::Weights(0));
    let Some(joint_count) = skin_joints else {
        if joint.is_some() || weight.is_some() {
            return Err("native glTF JOINTS_0/WEIGHTS_0 require a skin on their node".into());
        }
        return Ok(Vec::new());
    };
    let joint = joint.ok_or("native glTF skin requires JOINTS_0")?;
    let weight = weight.ok_or("native glTF skin requires WEIGHTS_0")?;
    if joint.dimensions() != Dimensions::Vec4
        || joint.count() != vertices
        || joint.normalized()
        || !matches!(joint.data_type(), DataType::U8 | DataType::U16)
    {
        return Err("native glTF JOINTS_0 requires an unsigned VEC4 per vertex".into());
    }
    if weight.dimensions() != Dimensions::Vec4
        || weight.count() != vertices
        || match weight.data_type() {
            DataType::F32 => weight.normalized(),
            DataType::U8 | DataType::U16 => !weight.normalized(),
            _ => true,
        }
    {
        return Err(
            "native glTF WEIGHTS_0 requires float or normalized unsigned VEC4 per vertex".into(),
        );
    }
    validate_accessor(&joint)?;
    validate_accessor(&weight)?;
    let reader = primitive.reader(|buffer| buffers.get(buffer.index()).map(AsRef::as_ref));
    let joints = reader
        .read_joints(0)
        .ok_or("cannot read native glTF JOINTS_0")?
        .into_u16();
    let weights = reader
        .read_weights(0)
        .ok_or("cannot read native glTF WEIGHTS_0")?
        .into_f32();
    let out = joints
        .zip(weights)
        .map(|(joints, weights)| {
            if joints
                .iter()
                .any(|&joint| usize::from(joint) >= joint_count)
                || weights.iter().any(|weight| !(0.0..=1.0).contains(weight))
            {
                return Err("native glTF joint index or weight is outside its range");
            }
            let sum: f32 = weights.iter().sum();
            if sum <= 1e-6 {
                return Err("native glTF vertex weights must have a nonzero sum");
            }
            Ok(Influence {
                joints,
                weights: weights.map(|w| w / sum),
            })
        })
        .collect::<Result<Vec<_>, _>>()?;
    if out.len() != vertices {
        return Err("native glTF skin attributes do not match the positions".into());
    }
    Ok(out)
}

#[derive(Debug)]
pub(super) struct Geometry {
    pub node: usize,
    pub skin: Option<usize>,
    pub positions: Vec<Vec3>,
    pub influences: Vec<Influence>,
}

fn unit_quaternion(q: Vec4) -> Result<Vec4, String> {
    let length_sq: f32 = q.iter().map(|n| n * n).sum();
    if !length_sq.is_finite() || !(0.5..=1.5).contains(&length_sq) {
        return Err("native glTF requires a finite near-unit quaternion".into());
    }
    Ok(q.map(|n| n / length_sq.sqrt()))
}

fn difference<const N: usize>(a: [f32; N], b: [f32; N], u: f32) -> [f32; N] {
    std::array::from_fn(|i| a[i] + (b[i] - a[i]) * u)
}

fn slerp(a: Vec4, mut b: Vec4, u: f32) -> Vec4 {
    let mut dot: f32 = a.into_iter().zip(b).map(|(x, y)| x * y).sum();
    if dot < 0. {
        b = b.map(|x| -x);
        dot = -dot;
    }
    let q = if dot > 0.9995 {
        difference(a, b, u)
    } else {
        let angle = dot.clamp(-1., 1.).acos();
        let denom = angle.sin();
        let f = ((1. - u) * angle).sin() / denom;
        let g = (u * angle).sin() / denom;
        std::array::from_fn(|i| a[i] * f + b[i] * g)
    };
    let norm: f32 = q.iter().map(|n| n * n).sum();
    q.map(|n| n / norm.sqrt())
}

#[derive(Debug)]
enum TrackValues {
    Translation(Vec<Vec3>),
    Rotation(Vec<Vec4>),
    Scale(Vec<Vec3>),
}

#[derive(Debug)]
struct Track {
    node: usize,
    times: Vec<f32>,
    step: bool,
    values: TrackValues,
}

impl Track {
    fn sample(&self, time: f32, local: &mut Local) {
        let Local::Trs {
            translation,
            rotation,
            scale,
        } = local
        else {
            unreachable!("only TRS nodes accepted for animation targets");
        };
        let next = self.times.partition_point(|&t| t <= time);
        let left = next.saturating_sub(1);
        let (right, frac) = if self.step || next == 0 || next == self.times.len() {
            (left, 0.)
        } else {
            (
                next,
                (time - self.times[left]) / (self.times[next] - self.times[left]),
            )
        };
        match &self.values {
            TrackValues::Translation(v) => *translation = difference(v[left], v[right], frac),
            TrackValues::Rotation(v) => *rotation = slerp(v[left], v[right], frac),
            TrackValues::Scale(v) => *scale = difference(v[left], v[right], frac),
        }
    }
}

#[derive(Debug)]
struct Clip {
    name: String,
    duration: f32,
    tracks: Vec<Track>,
}

pub(super) fn check_skin_budget(count: usize) -> Result<(), String> {
    if count >= MAX_SKINS {
        Err("native glTF supports at most 16 skins per model".into())
    } else {
        Ok(())
    }
}

#[derive(Debug)]
struct PoseScratch {
    locals: Vec<Option<Local>>,
    globals: Vec<Matrix>,
    palettes: HashMap<usize, Vec<Matrix>>,
}

#[derive(Debug)]
pub(super) struct Rig {
    scratch: RefCell<PoseScratch>,
    nodes: Vec<Node>,
    geometries: Vec<Geometry>,
    skins: HashMap<usize, Skin>,
    clips: Vec<Clip>,
}

impl Rig {
    pub(super) fn load(
        document: &gltf::Gltf,
        buffers: &Buffers<'_>,
        nodes: Vec<Node>,
        geometries: Vec<Geometry>,
        skins: HashMap<usize, Skin>,
    ) -> Result<Self, String> {
        let node_count = document.nodes().len();
        let active = nodes
            .iter()
            .map(|node| (node.index, node.local))
            .collect::<HashMap<_, _>>();
        if skins
            .values()
            .any(|skin| skin.joints.iter().any(|id| !active.contains_key(id)))
        {
            return Err("native glTF skin references a joint outside its active scene".into());
        }
        if document.animations().len() > MAX_CLIPS {
            return Err("native glTF supports at most 32 animation clips".into());
        }
        let mut clips = Vec::new();
        let mut names = HashSet::new();
        let mut total_keys = 0;
        for animation in document.animations() {
            // gltf-json validates the channel's sampler index, but not all
            // target fields. Check those before the gltf accessors unwrap.
            let raw = &document.as_json().animations[animation.index()];
            if raw.channels.len() > MAX_TRACKS_PER_CLIP || raw.samplers.len() > MAX_TRACKS_PER_CLIP
            {
                return Err("native glTF animation exceeds its 512 tracks per clip".into());
            }
            if raw.channels.iter().any(|channel| {
                channel.target.node.value() >= node_count
                    || !matches!(
                        channel.target.path,
                        gltf::json::validation::Checked::Valid(_)
                    )
            }) {
                return Err("native glTF animation has an invalid target node or property".into());
            }
            let name = animation
                .name()
                .filter(|name| !name.is_empty())
                .map(str::to_owned)
                .unwrap_or_else(|| format!("animation-{}", animation.index()));
            if name.len() > 192 || name.chars().any(char::is_control) || !names.insert(name.clone())
            {
                return Err(
                    "native glTF clip names must be unique, printable and at most 192 bytes".into(),
                );
            }
            let mut targets = HashSet::new();
            let mut tracks = Vec::new();
            let mut duration = 0.0f32;
            for channel in animation.channels() {
                let target = channel.target();
                let node = target.node().index();
                let Some(local) = active.get(&node) else {
                    return Err("native glTF animation target is outside its active scene".into());
                };
                if !matches!(local, Local::Trs { .. }) {
                    return Err(
                        "native glTF animation requires TRS rather than matrix targets".into(),
                    );
                }
                let property = target.property();
                let tag = match property {
                    Property::Translation => 0,
                    Property::Rotation => 1,
                    Property::Scale => 2,
                    Property::MorphTargetWeights => {
                        return Err("native glTF animation does not support morph weights".into());
                    }
                };
                if !targets.insert((node, tag)) {
                    return Err(
                        "native glTF animation repeats a target property in one clip".into(),
                    );
                }
                let sampler = channel.sampler();
                let step = match sampler.interpolation() {
                    Interpolation::Step => true,
                    Interpolation::Linear => false,
                    Interpolation::CubicSpline => {
                        return Err(
                            "native glTF animation supports STEP/LINEAR, not CUBICSPLINE".into(),
                        );
                    }
                };
                let input = sampler.input();
                let output = sampler.output();
                let key_count = input.count();
                if input.data_type() != DataType::F32
                    || input.dimensions() != Dimensions::Scalar
                    || input.normalized()
                    || key_count == 0
                    || key_count > MAX_KEYS - total_keys
                    || output.count() != key_count
                {
                    return Err("native glTF animation needs matching, bounded float time and value streams".into());
                }
                validate_accessor(&input)?;
                validate_accessor(&output)?;
                let valid_output = if property == Property::Rotation {
                    output.dimensions() == Dimensions::Vec4
                        && match output.data_type() {
                            DataType::F32 => !output.normalized(),
                            DataType::I8 | DataType::U8 | DataType::I16 | DataType::U16 => {
                                output.normalized()
                            }
                            _ => false,
                        }
                } else {
                    output.data_type() == DataType::F32
                        && output.dimensions() == Dimensions::Vec3
                        && !output.normalized()
                };
                if !valid_output {
                    return Err("native glTF animation output does not match its TRS target".into());
                }
                let reader =
                    channel.reader(|buffer| buffers.get(buffer.index()).map(AsRef::as_ref));
                let times = reader
                    .read_inputs()
                    .ok_or("cannot read native glTF animation times")?
                    .collect::<Vec<_>>();
                if times.len() != key_count
                    || times.iter().any(|t| !(0.0..=MAX_TIME).contains(t))
                    || times.windows(2).any(|pair| pair[0] >= pair[1])
                {
                    return Err("native glTF animation times must increase strictly within 0..=36000 seconds".into());
                }
                let values = match reader
                    .read_outputs()
                    .ok_or("cannot read native glTF animation values")?
                {
                    ReadOutputs::Translations(values) => {
                        TrackValues::Translation(collect_vectors(values, key_count)?)
                    }
                    ReadOutputs::Scales(values) => {
                        TrackValues::Scale(collect_vectors(values, key_count)?)
                    }
                    ReadOutputs::Rotations(values) => {
                        let values = values
                            .into_f32()
                            .map(unit_quaternion)
                            .collect::<Result<Vec<_>, _>>()?;
                        if values.len() != key_count {
                            return Err("native glTF rotation needs a quaternion per key".into());
                        }
                        TrackValues::Rotation(values)
                    }
                    ReadOutputs::MorphTargetWeights(_) => {
                        return Err("native glTF animation does not support morph weights".into());
                    }
                };
                duration = duration.max(times[key_count - 1]);
                total_keys += key_count;
                tracks.push(Track {
                    node,
                    times,
                    step,
                    values,
                });
            }
            if tracks.is_empty() {
                return Err("native glTF animation has no transform tracks".into());
            }
            clips.push(Clip {
                name,
                duration,
                tracks,
            });
        }
        let palettes = skins
            .iter()
            .map(|(&index, skin)| (index, Vec::with_capacity(skin.joints.len())))
            .collect();
        Ok(Self {
            scratch: RefCell::new(PoseScratch {
                locals: vec![None; node_count],
                globals: vec![identity(); node_count],
                palettes,
            }),
            nodes,
            geometries,
            skins,
            clips,
        })
    }

    fn select_clip(&self, name: &str) -> Result<Option<&Clip>, String> {
        if name.is_empty() {
            Ok(self.clips.first())
        } else {
            self.clips
                .iter()
                .find(|clip| clip.name == name)
                .map(Some)
                .ok_or_else(|| format!("native glTF has no clip {name:?}"))
        }
    }

    pub(super) fn clip_duration(&self, name: &str) -> Result<f32, String> {
        Ok(self.select_clip(name)?.map_or(0., |clip| clip.duration))
    }

    pub(super) fn bind_into(&self, out: &mut Vec<Vec<Vec3>>) -> Result<(), String> {
        self.evaluate(None, 0., out)
    }

    pub(super) fn pose_into(
        &self,
        clip: &str,
        seconds: f32,
        out: &mut Vec<Vec<Vec3>>,
    ) -> Result<(), String> {
        if !seconds.is_finite() {
            return Err("native glTF animation time must be finite".into());
        }
        let clip = self.select_clip(clip)?;
        let t = clip.map_or(0., |clip| seconds.clamp(0., clip.duration));
        self.evaluate(clip, t, out)
    }

    fn evaluate(
        &self,
        clip: Option<&Clip>,
        t: f32,
        out: &mut Vec<Vec<Vec3>>,
    ) -> Result<(), String> {
        // The scene owns the asset and evaluates on its own render thread.
        // A retained workspace avoids per-frame node/palette allocations.
        let mut scratch = self.scratch.borrow_mut();
        let PoseScratch {
            locals,
            globals,
            palettes,
        } = &mut *scratch;
        for node in &self.nodes {
            locals[node.index] = Some(node.local);
        }
        if let Some(clip) = clip {
            for track in &clip.tracks {
                track.sample(t, locals[track.node].as_mut().unwrap());
            }
        }
        for node in &self.nodes {
            let local = locals[node.index].unwrap().matrix();
            let parent = node.parent.map_or_else(identity, |id| globals[id]);
            globals[node.index] = concatenate(parent, local)?;
        }
        for (&index, skin) in &self.skins {
            let matrix = palettes
                .get_mut(&index)
                .expect("one palette per imported skin");
            matrix.clear();
            for (&joint, &bind) in skin.joints.iter().zip(&skin.inverse_bind) {
                matrix.push(concatenate(globals[joint], bind)?);
            }
        }

        out.resize_with(self.geometries.len(), Vec::new);
        for (geometry, vertices) in self.geometries.iter().zip(out) {
            vertices.clear();
            vertices.reserve(geometry.positions.len());
            if let Some(skin) = geometry.skin {
                // Skinning runs directly in scene space. The mesh node's world
                // matrix and its inverse cancel as specified by glTF.
                let palette = &palettes[&skin];
                for (&position, influence) in geometry.positions.iter().zip(&geometry.influences) {
                    let mut point = [0.; 3];
                    for (&joint, &weight) in influence.joints.iter().zip(&influence.weights) {
                        if weight == 0. {
                            continue;
                        }
                        let p = point3(palette[usize::from(joint)], position);
                        for axis in 0..3 {
                            point[axis] += p[axis] * weight;
                        }
                    }
                    save_position(vertices, point)?;
                }
            } else {
                let m = globals[geometry.node];
                for &position in &geometry.positions {
                    save_position(vertices, point3(m, position))?;
                }
            }
        }
        Ok(())
    }
}

fn collect_vectors(
    values: impl Iterator<Item = Vec3>,
    expected: usize,
) -> Result<Vec<Vec3>, String> {
    let values = values.collect::<Vec<_>>();
    if values.len() != expected || values.iter().any(|v| !bounded(v)) {
        return Err("native glTF translation/scale keys must be finite and bounded".into());
    }
    Ok(values)
}

fn point3(m: Matrix, [x, y, z]: Vec3) -> Vec3 {
    let [x, y, z, _] = transform(m, [x, y, z, 1.]);
    [x, y, z]
}

fn save_position(vertices: &mut Vec<Vec3>, point: Vec3) -> Result<(), String> {
    if !bounded(&point) {
        return Err("native glTF posed geometry contains invalid or oversized coordinates".into());
    }
    vertices.push(point);
    Ok(())
}
