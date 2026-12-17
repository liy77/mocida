//! Bounded static PNG sprites for the native 3D pass, with a world-space foot anchor.
use super::{albedo, find_prop, is_format_call, only, scene, Assets, Element, Expr, ExprKind};
use super::{Literal, PropValue, StrPart};
use mui_syntax::style;
use std::path::PathBuf;

pub(super) const INDICES: [u32; 6] = [0, 1, 2, 0, 2, 3];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub(super) enum Billboard {
    Fixed = 0,
    YAxis = 1,
    Spherical = 2,
}

#[derive(Debug)]
pub(super) struct Sprite {
    pub path: PathBuf,
    /// Matches the SDL sprite position: the bottom edge's midpoint, not the center.
    pub origin: [f32; 3],
    pub size: [f32; 2],
    pub tint: [f32; 3],
    /// Authored opacity times tint alpha; the shader multiplies the PNG alpha.
    pub opacity: f32,
    pub billboard: Billboard,
}

fn literal_path(expr: &Expr) -> Option<String> {
    let mut expr = expr;
    if let ExprKind::Call { callee, args, .. } = &expr.kind {
        if is_format_call(callee) && args.len() == 1 {
            expr = &args[0];
        }
    }
    let ExprKind::Literal(Literal::Str(text)) = &expr.kind else {
        return None;
    };
    text.parts
        .iter()
        .map(|part| match part {
            StrPart::Lit(s) => Some(s.as_str()),
            _ => None,
        })
        .collect::<Option<String>>()
        .filter(|value| !value.trim().is_empty())
}

impl Sprite {
    pub(super) fn parse(el: &Element, assets: &Assets) -> Result<Option<Self>, String> {
        only(
            el,
            &[
                "source",
                "src",
                "x",
                "y",
                "z",
                "depth",
                "width",
                "height",
                "billboard",
                "castsShadow",
                "casts_shadow",
                "tint",
                "opacity",
                "visible",
            ],
        )?;
        if !el.children.is_empty() {
            return Err("native Sprite3D cannot contain child elements".into());
        }

        let mut source = el.positional.as_ref();
        for name in ["source", "src"] {
            if let Some(prop) = find_prop(el, name) {
                let PropValue::Expr(expr) = &prop.value else {
                    return Err("native Sprite3D source needs a literal PNG name".into());
                };
                if source.replace(expr).is_some() {
                    return Err("native Sprite3D needs exactly one source".into());
                }
            }
        }
        let source = source
            .and_then(literal_path)
            .ok_or("native Sprite3D source needs a literal PNG name")?;
        let x = scene::number(el, "x", 0., 1.0e6)?;
        let y = scene::number(el, "y", 0., 1.0e6)?;
        if find_prop(el, "z").is_some() && find_prop(el, "depth").is_some() {
            return Err("native Sprite3D needs at most one z/depth value".into());
        }
        let z_prop = if find_prop(el, "depth").is_some() {
            "depth"
        } else {
            "z"
        };
        let z = scene::number(el, z_prop, 0., 1.0e6)?;
        let width = scene::number(el, "width", 32., 1.0e6)?;
        let height = scene::number(el, "height", 32., 1.0e6)?;
        if width <= 0. || height <= 0. {
            return Err("native Sprite3D requires positive width and height".into());
        }
        let billboard = if find_prop(el, "billboard").is_none() {
            Billboard::YAxis
        } else {
            match style::enum_member(el, "billboard").as_deref() {
                Some("none") => Billboard::Fixed,
                Some("yaxis" | "y-axis" | "y_axis") => Billboard::YAxis,
                Some("spherical") => Billboard::Spherical,
                _ => {
                    return Err(
                        "native Sprite3D billboard must be none, yAxis, or spherical".into(),
                    )
                }
            }
        };
        let mut shadows_authored = false;
        for name in ["castsShadow", "casts_shadow"] {
            if find_prop(el, name).is_some() {
                if shadows_authored {
                    return Err("native Sprite3D needs at most one castsShadow value".into());
                }
                shadows_authored = true;
                if style::bool_prop(el, name) != Some(false) {
                    return Err("native Sprite3D supports only castsShadow: false".into());
                }
            }
        }
        let mut opacity = scene::number(el, "opacity", 1., 1.)?;
        if opacity < 0. {
            return Err("native Sprite3D opacity must be in 0..=1".into());
        }
        let tint = if find_prop(el, "tint").is_some() {
            let color = style::color_prop(el, "tint")
                .ok_or("native Sprite3D tint needs a literal hex color")?;
            opacity *= f32::from(color.a) / 255.;
            [color.r, color.g, color.b].map(|component| f32::from(component) / 255.)
        } else {
            [1.; 3]
        };
        if find_prop(el, "visible").is_some() {
            match style::bool_prop(el, "visible") {
                Some(true) => (),
                Some(false) => return Ok(None),
                _ => return Err("native Sprite3D visible needs a literal bool".into()),
            }
        }
        let path = assets.resolve_scene_asset(&source, "png", albedo::MAX_BYTES)?;
        Ok(Some(Self {
            path,
            origin: [x, y, z],
            size: [width, height],
            tint,
            opacity,
            billboard,
        }))
    }

    /// GPU billboards bind local offsets and the origin separately. Construct
    /// these offsets directly so a distant origin cannot round away a small sprite.
    pub(super) fn local_vertices(&self) -> [scene::Vertex; 4] {
        let [width, height] = self.size;
        [[0., 0.], [1., 0.], [1., 1.], [0., 1.]].map(|uv| scene::Vertex {
            xyz: [(uv[0] - 0.5) * width, (uv[1] - 1.) * height, 0.],
            rgb: self.tint,
            uv,
        })
    }

    /// Use the world-space right/down vectors of native Scene3D's FPS camera.
    /// At zero angles even the billboards are an XY quad. The bottom-center
    /// anchor stays fixed while rotating; PNG UVs run from top-left to bottom-right.
    pub(super) fn vertices(&self, yaw_deg: f32, pitch_deg: f32) -> [scene::Vertex; 4] {
        let (sy, cy) = match self.billboard {
            Billboard::Fixed => (0., 1.),
            _ => yaw_deg.to_radians().sin_cos(),
        };
        let (sp, cp) = match self.billboard {
            Billboard::Spherical => pitch_deg.to_radians().sin_cos(),
            _ => (0., 1.),
        };
        let right = [cy, 0., sy];
        let down = [sy * sp, cp, -cy * sp];
        self.local_vertices().map(|mut vertex| {
            let [x, y, _] = vertex.xyz;
            vertex.xyz =
                std::array::from_fn(|axis| self.origin[axis] + x * right[axis] + y * down[axis]);
            vertex
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use mui_syntax::ast::Node;
    use std::path::Path;

    fn parse(args: &str) -> Result<Option<Sprite>, String> {
        let doc = mui_syntax::parse(&format!("view Demo() {{ Sprite3D({args}) }}"));
        assert!(doc.errors.is_empty(), "{:?}", doc.errors);
        let Node::Element(element) = &doc.views[0].body[0] else {
            panic!("expected a sprite element");
        };
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../mui/examples");
        let assets = Assets::new(&doc, Some(&root)).unwrap();
        Sprite::parse(element, &assets)
    }

    #[test]
    fn honors_sdl_source_aliases_foot_anchor_and_native_opacity() {
        let sprite = parse(
            "src: \"assets/native_scene3d_tiles.png\", x: 8, y: 24, depth: -150, \
             width: 12, height: 16, tint: #33669980, opacity: 0.5",
        )
        .unwrap()
        .unwrap();
        assert!(sprite.path.ends_with("native_scene3d_tiles.png"));
        assert_eq!(sprite.origin, [8., 24., -150.]);
        assert_eq!(sprite.size, [12., 16.]);
        assert_eq!(sprite.billboard, Billboard::YAxis);
        assert_eq!(sprite.tint, [0.2, 0.4, 0.6]);
        assert!((sprite.opacity - 64. / 255.).abs() < f32::EPSILON);
        let quad = sprite.vertices(0., 0.);
        assert_eq!(quad[0].xyz, [2., 8., -150.]);
        assert_eq!(quad[2].xyz, [14., 24., -150.]);
        assert_eq!(quad[0].uv, [0., 0.]);
        assert_eq!(quad[2].uv, [1., 1.]);
        assert_eq!(sprite.local_vertices()[0].xyz, [-6., -16., 0.]);
        assert_eq!(INDICES, [0, 1, 2, 0, 2, 3]);
    }

    #[test]
    fn cylindrical_and_spherical_sprites_rotate_differently() {
        let mut sprite = parse("\"assets/native_scene3d_tiles.png\"")
            .unwrap()
            .unwrap();
        let upright = sprite.vertices(90., 45.);
        assert!((upright[0].xyz[0]).abs() < 0.00001);
        assert_eq!(upright[0].xyz[1], -32.);
        assert_eq!(upright[0].xyz[2], -16.);
        sprite.billboard = Billboard::Spherical;
        let pitched = sprite.vertices(90., 45.);
        assert!(pitched[0].xyz[0] < -22.);
        assert!(pitched[0].xyz[1] > -23.);
        for axis in 0..3 {
            assert!(
                ((pitched[2].xyz[axis] + pitched[3].xyz[axis]) / 2. - sprite.origin[axis]).abs()
                    < 0.00001
            );
        }
        sprite.billboard = Billboard::Fixed;
        let fixed = sprite.vertices(90., 45.);
        assert_eq!(fixed[0].xyz, [-16., -32., 0.]);
    }

    #[test]
    fn fails_closed_for_nonlocal_or_unimplemented_sprite_features() {
        for (args, error) in [
            ("\"../escape.png\"", "document-relative png"),
            (
                "\"assets/native_scene3d_tiles.png\", castsShadow: true",
                "castsShadow: false",
            ),
            (
                "\"assets/native_scene3d_tiles.png\", billboard: disabled",
                "billboard must",
            ),
            (
                "\"assets/native_scene3d_tiles.png\", width: 0",
                "positive width",
            ),
            (
                "\"assets/native_scene3d_tiles.png\", source: \"foo.png\"",
                "exactly one source",
            ),
        ] {
            assert!(parse(args).unwrap_err().contains(error), "{args}");
        }
        assert!(parse("\"missing.png\", visible: false").unwrap().is_none());
    }
}
