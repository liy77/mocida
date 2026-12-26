//! World profile shared by MUI scenes, audio and simulation. Read once per Play.
use std::sync::OnceLock;

#[derive(Debug, Clone)]
pub struct Config {
    pub audio: bool,
    pub pulse_gain: i32,
    pub layers: bool,
    pub threshold: i32,
    pub layer_mode: i32,
    pub pcg: bool,
    pub seed: i32,
    pub density: i32,
    pub partition: bool,
    pub radius: i32,
    pub perception: bool,
    pub hearing: i32,
    pub memory: i32,
}

pub fn config() -> &'static Config {
    static PROFILE: OnceLock<Config> = OnceLock::new();
    PROFILE.get_or_init(|| {
        let path = std::env::var_os("MOCIDA_WORLD_PROFILE")
            .unwrap_or_else(|| "data/world_systems.cfg".into());
        Config::parse(&std::fs::read_to_string(path).unwrap_or_default())
    })
}

impl Config {
    pub fn parse(src: &str) -> Self {
        let values: std::collections::HashMap<_, _> = src
            .lines()
            .filter_map(|line| {
                let (k, v) = line.split_once('=')?;
                Some((k.trim(), v.trim().parse::<i32>().ok()?))
            })
            .collect();
        let get =
            |k: &str, default, lo, hi| values.get(k).copied().unwrap_or(default).clamp(lo, hi);
        Self {
            audio: get("audio", 0, 0, 1) == 1,
            pulse_gain: get("pulse_gain", 65, 0, 100),
            layers: get("layers", 0, 0, 1) == 1,
            threshold: get("threshold", 38, 0, 100),
            layer_mode: get("layer_mode", 0, 0, 2),
            pcg: get("pcg", 0, 0, 1) == 1,
            seed: get("seed", 1147, 0, 999999),
            density: get("density", 70, 0, 100),
            partition: get("partition", 0, 0, 1) == 1,
            radius: get("radius", 2, 1, 5),
            perception: get("perception", 0, 0, 1) == 1,
            hearing: get("hearing", 100, 25, 250),
            memory: get("memory", 6, 1, 30),
        }
    }

    pub fn hallucination(&self, sanity_percent: f32, previous: bool) -> bool {
        self.layers
            && match self.layer_mode {
                1 => false,
                2 => true,
                _ => {
                    sanity_percent < (self.threshold + if previous { 4 } else { 0 }).min(100) as f32
                }
            }
    }

    /// Fixed integer hash. Material parts with the same anchor share the roll.
    pub fn roll(&self, group: &str, x: f32, z: f32) -> u32 {
        let mut h = 2166136261u32 ^ self.seed as u32;
        for b in group
            .bytes()
            .chain((x.round() as i32).to_le_bytes())
            .chain((z.round() as i32).to_le_bytes())
        {
            h = (h ^ b as u32).wrapping_mul(16777619);
        }
        h ^ (h >> 16)
    }
}

pub fn cell(x: f32, z: f32, size: f32) -> [i32; 2] {
    [(x / size).floor() as i32, (z / size).floor() as i32]
}
pub fn in_range(a: [i32; 2], b: [i32; 2], radius: i32) -> bool {
    a[0].abs_diff(b[0]).max(a[1].abs_diff(b[1])) <= radius as u32
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn profile() {
        let off = Config::parse("");
        assert!(!off.audio && !off.pcg && !off.layers && !off.partition && !off.perception);
        let c = Config::parse("layers=1\nradius=-10\nmemory=abc\nhearing=600");
        assert_eq!((c.radius, c.memory, c.hearing), (1, 6, 250));
        assert!(c.hallucination(37., false) && c.hallucination(40., true));
        assert!(!c.hallucination(40., false) && !c.hallucination(42., true));
    }
    #[test]
    fn grid_and_seed() {
        let c = Config::parse("seed=10");
        assert_eq!(c.roll("rose", -15., 3.), c.roll("rose", -15., 3.));
        assert_ne!(
            c.roll("rose", -15., 3.),
            Config::parse("seed=11").roll("rose", -15., 3.)
        );
        assert_eq!(cell(-1., -100., 100.), [-1, -1]);
        assert!(!in_range([-1, -1], [2, 0], 2));
        assert!(in_range([-1, -1], [2, 0], 3));
    }
}
