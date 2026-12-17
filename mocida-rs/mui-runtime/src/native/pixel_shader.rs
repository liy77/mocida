//! Loads only the bounded document-local RGB expression for the D3D12 host.
//! The driver repeats validation against its expression-token contract.
use super::Assets;
use std::io::Read;

const MAX_BYTES: u64 = 1024;

pub(super) fn load(assets: &Assets, source: &str) -> Result<Vec<u8>, String> {
    let path = assets.resolve_scene_asset(source, "hlsl", MAX_BYTES)?;
    let mut bytes = Vec::new();
    std::fs::File::open(path)
        .and_then(|f| f.take(MAX_BYTES + 1).read_to_end(&mut bytes))
        .map_err(|_| format!("cannot read native Scene3D pixel expression: {source}"))?;
    if bytes.len() as u64 > MAX_BYTES
        || !bytes
            .iter()
            .all(|c| matches!(*c, b'\t' | b'\r' | b'\n' | 32..=126))
        || bytes.iter().all(u8::is_ascii_whitespace)
    {
        return Err(
            "native Scene3D pixel expression requires 1..1024 bytes of ASCII HLSL expression"
                .into(),
        );
    }
    Ok(bytes)
}
