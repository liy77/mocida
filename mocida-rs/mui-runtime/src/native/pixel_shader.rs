//! Loads bounded document-local HLSL for the D3D12 host.
//! The driver checks the expression-token contract or compiles a trusted
//! local shader program without a filesystem include resolver.
use super::Assets;
use std::io::Read;

const MAX_EXPRESSION_BYTES: u64 = 1024;
const MAX_PROGRAM_BYTES: u64 = 16 * 1024;

pub(super) fn load(assets: &Assets, source: &str) -> Result<Vec<u8>, String> {
    load_hlsl(assets, source, MAX_EXPRESSION_BYTES, "pixel expression")
}

pub(super) fn load_program(assets: &Assets, source: &str) -> Result<Vec<u8>, String> {
    load_hlsl(assets, source, MAX_PROGRAM_BYTES, "shader program")
}

fn load_hlsl(assets: &Assets, source: &str, limit: u64, kind: &str) -> Result<Vec<u8>, String> {
    let path = assets.resolve_scene_asset(source, "hlsl", limit)?;
    let mut bytes = Vec::new();
    std::fs::File::open(path)
        .and_then(|f| f.take(limit + 1).read_to_end(&mut bytes))
        .map_err(|_| format!("cannot read native Scene3D {kind}: {source}"))?;
    if bytes.len() as u64 > limit
        || !bytes
            .iter()
            .all(|c| matches!(*c, b'\t' | b'\r' | b'\n' | 32..=126))
        || bytes.iter().all(u8::is_ascii_whitespace)
    {
        return Err(format!(
            "native Scene3D {kind} requires 1..{limit} bytes of ASCII HLSL source"
        ));
    }
    Ok(bytes)
}
