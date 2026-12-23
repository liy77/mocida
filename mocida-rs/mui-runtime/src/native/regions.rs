//! Conservative native preflight for standalone portable material regions.
use super::*;

fn number(el: &Element, name: &str, default: f32, max: f32) -> Result<f32, String> {
    if find_prop(el, name).is_none() {
        return Ok(default);
    }
    style::f32_prop(el, name)
        .filter(|v| (0.0..=max).contains(v))
        .ok_or_else(|| format!("Glass: {name} must be a literal in 0..={max}"))
}

fn token(el: &Element, name: &str) -> Result<Option<String>, String> {
    if find_prop(el, name).is_none() {
        return Ok(None);
    }
    style::enum_member(el, name)
        .map(Some)
        .ok_or_else(|| format!("Glass: {name} requires a fixed material name"))
}

pub(super) fn style(el: &Element, c: &mut ffi::UINativeControl) -> Result<(), String> {
    only(
        el,
        &[
            "x","y","noise",
            "effect",
            "method",
            "metalPreset",
            "pointerLight",
            "width",
            "height",
            "radius",
            "blur",
            "refraction",
            "tint",
            "tintOpacity",
        ],
    )?;
    if number(el,"noise",0.,1.)?!=0. {return Err("portable regions require noise: 0".into());}
    let effect = token(el, "effect")?;
    let method = token(el, "method")?;
    let material = match method.as_deref().or(effect.as_deref()) {
        Some("liquid" | "liquid-glass" | "liquidglass") => ffi::UI_NATIVE_MATERIAL_GLASS.0 as i32,
        Some("liquid-metal" | "liquidmetal" | "metal") => ffi::UI_NATIVE_MATERIAL_METAL.0 as i32,
        Some("vibrancy-sidebar" | "vibrancy" | "portable-vibrancy") => ffi::UI_NATIVE_MATERIAL_VIBRANCY.0 as i32,
        _ => return Err("Glass: native regions require a portable material".into()),
    };
    let glass = material == ffi::UI_NATIVE_MATERIAL_GLASS.0 as i32;
    let metal = material == ffi::UI_NATIVE_MATERIAL_METAL.0 as i32;
    let alloy = match token(el, "metalPreset")?.as_deref() {
        None => ffi::UI_NATIVE_ALLOY_CHROME,
        Some("chrome") if metal => ffi::UI_NATIVE_ALLOY_CHROME,
        Some("gold") if metal => ffi::UI_NATIVE_ALLOY_GOLD,
        Some("gunmetal") if metal => ffi::UI_NATIVE_ALLOY_GUNMETAL,
        Some("rose") if metal => ffi::UI_NATIVE_ALLOY_ROSE,
        _ => return Err("Glass: metalPreset requires liquid-metal and a supported alloy".into()),
    }
    .0 as i32;
    if !glass && (find_prop(el, "blur").is_some() || find_prop(el, "refraction").is_some()) {
        return Err("Glass: blur and refraction require liquid-glass".into());
    }
    let tint = match find_prop(el, "tint") {
        Some(_) => match style::color_prop(el, "tint") {
            Some(rgb) if rgb.a == 255 => u32::from_be_bytes([255, rgb.r, rgb.g, rgb.b]),
            _ => return Err("Glass: use an opaque tint plus tintOpacity".into()),
        },
        None => 0,
    };
    let pointer_light = match find_prop(el, "pointerLight") {
        Some(_) => style::bool_prop(el, "pointerLight")
            .ok_or("Glass: pointerLight must be a literal boolean")?,
        None => false,
    };
    let style = ffi::UINativeRegionStyle {
        material,
        tint,
        radius: number(el, "radius", 18.0, 512.0)?,
        blur: number(el, "blur", if glass { 12.0 } else { 0.0 }, 32.0)?,
        opacity: number(
            el,
            "tintOpacity",
            if glass {
                0.18
            } else if metal {
                1.0
            } else {
                0.78
            },
            1.0,
        )?,
        refraction: number(el, "refraction", if glass { 0.6 } else { 0.0 }, 1.0)?,
        alloy,
        pointerLight: i32::from(pointer_light),
    };
    // Both pointers reference active stack borrows; native code copies values.
    if unsafe { ffi::UINative_InitMaterialRegion(c, &style) } == 0 {
        return Err("invalid portable native material".into());
    }
    Ok(())
}
