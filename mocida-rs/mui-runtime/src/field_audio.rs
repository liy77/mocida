//! Persistent emitters. Each source name is a voice, shared across view rebuilds.
use super::{int_signal_prop, style, Ctx, Element, Rc, RefCell, Signal, Sound};
use std::{collections::HashMap, rc::Weak};
type Int = Rc<RefCell<Signal<i32>>>;
thread_local! {
    static BANK: RefCell<HashMap<String, Weak<RefCell<Voice>>>> = RefCell::new(HashMap::new());
}
extern "C" {
    fn UISound_Field(
        s: *mut mocida::sys::UISound,
        left: f32,
        right: f32,
        repeat: i32,
        restart: i32,
    ) -> i32;
}
#[derive(Default)]
struct Voice {
    sound: Option<Sound>,
    running: bool,
    failed: bool,
    previous: i32,
    gain: f32,
    last: Option<u64>,
}
pub(super) struct Emitter {
    source: String,
    voice: Rc<RefCell<Voice>>,
    level: Int,
    volume: Option<Int>,
    mode: Option<Int>,
    trigger: Option<Int>,
    listener: Option<(Int, Int, Int)>,
    x: f32,
    z: f32,
    radius: f32,
    gain: f32,
    trace: bool,
}
impl Emitter {
    pub(super) fn bind(ctx: &Ctx, el: &Element, source: String, level: Int) -> Self {
        let sig = |s| int_signal_prop(ctx, el, s);
        let param = |s, d| style::f32_prop(el, s).unwrap_or(d);
        let trigger = sig("trigger");
        let id = super::prop_string_value(ctx, el, "voiceId").unwrap_or_default();
        let key = format!("{source}#{id}");
        let voice = BANK.with(|bank| {
            let mut bank = bank.borrow_mut();
            if let Some(old) = bank.get(&key).and_then(Weak::upgrade) {
                return old;
            }
            bank.retain(|_, v| v.strong_count() > 0);
            let voice = Rc::new(RefCell::new(Voice {
                previous: trigger.as_ref().map_or(0, |v| v.borrow().get()),
                ..Voice::default()
            }));
            bank.insert(key, Rc::downgrade(&voice));
            voice
        });
        let listener = sig("listenerX")
            .zip(sig("listenerZ"))
            .zip(sig("listenerYaw"))
            .map(|((x, z), yaw)| (x, z, yaw));
        Self {
            source,
            voice,
            level,
            volume: sig("volStep"),
            mode: sig("fieldOutput"),
            trigger,
            listener,
            x: param("emitterX", 0.),
            z: param("emitterZ", 0.),
            radius: param("radius", 650.).max(1.),
            gain: param("gain", 1.).clamp(0., 1.),
            trace: std::env::var_os("MOCIDA_FIELD_TRACE").is_some(),
        }
    }
    pub(super) fn update(&self, now: u64) {
        let mut v = self.voice.borrow_mut();
        let dt = v
            .last
            .replace(now)
            .map_or(16, |last| now.saturating_sub(last))
            .min(100) as f32;
        let level = self.level.borrow().get().clamp(0, 10) as f32;
        let master = self
            .volume
            .as_ref()
            .map_or(10, |s| s.borrow().get().clamp(0, 10)) as f32;
        let repeat = self.trigger.is_none();
        let cue = self.trigger.as_ref().map_or(0, |s| s.borrow().get());
        let fired = cue != 0 && cue != v.previous;
        v.previous = cue;
        if level == 0. || master == 0. {
            if v.running {
                if let Some(sound) = &mut v.sound {
                    sound.stop();
                }
                if self.trace {
                    eprintln!("field stop {}", self.source);
                }
            }
            v.running = false;
            v.gain = 0.;
            return;
        }
        if v.failed || (!repeat && !fired && !v.running) {
            return;
        }
        let mut target = level * master * 0.01 * self.gain;
        let mut pan = 0.;
        if let Some((x, z, yaw)) = &self.listener {
            let dx = self.x - x.borrow().get() as f32;
            let dz = self.z - z.borrow().get() as f32;
            let d2 = dx * dx + dz * dz;
            let (sin, cos) = (yaw.borrow().get() as f32).to_radians().sin_cos();
            let dist = (d2 + 10000.).sqrt();
            let mode = self.mode.as_ref().map_or(1, |s| s.borrow().get());
            if mode != 0 {
                pan = (cos * dx + sin * dz) / dist;
            }
            if mode == 2 {
                target *= 1. - 0.32 * ((cos * dz - sin * dx) / dist).max(0.);
            }
            target *= (1. - d2 / (self.radius * self.radius)).max(0.).powi(2);
        }
        if repeat {
            let old = v.gain;
            v.gain += (target - old) * (dt / 170.).min(1.);
        } else {
            v.gain = target;
        }
        if repeat && target == 0. && v.gain < 0.0001 {
            if v.running {
                if let Some(sound) = &mut v.sound {
                    sound.stop();
                }
                v.running = false;
            }
            return;
        }
        if v.sound.is_none() {
            match Sound::load_wav(&self.source) {
                Ok(s) => v.sound = Some(s),
                Err(e) => {
                    v.failed = true;
                    eprintln!("field load {}: {e}", self.source);
                    return;
                }
            }
        }
        let restart = fired || !v.running;
        let left = v.gain * (1. - pan).max(0.).sqrt();
        let right = v.gain * (1. + pan).max(0.).sqrt();
        if restart && self.trace {
            eprintln!(
                "field start {} L={left:.4} R={right:.4} cue={cue}",
                self.source
            );
        }
        let ptr = v.sound.as_ref().unwrap().as_ptr();
        v.running = unsafe { UISound_Field(ptr, left, right, repeat as i32, restart as i32) != 0 };
        if repeat && !v.running {
            v.failed = true;
            eprintln!("field stream failed {}", self.source);
        }
    }
}
