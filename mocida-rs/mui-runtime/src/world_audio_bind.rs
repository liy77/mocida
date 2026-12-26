//! One adaptive score per MUI document. Preserve the beat during layout rebuilds.
//! Audio(worldSanity: sanity, sanityScale: 100, worldActive: exploring,
//!       volStep: master, musicVolume: music, musicDuck: speaking)
use super::{int_signal_prop, style, Ctx, Element, Rc, RefCell, Signal};
use crate::{world_audio, world_systems};
use std::rc::Weak;

type Int = Rc<RefCell<Signal<i32>>>;
thread_local! {
    static TRANSPORT: RefCell<Weak<RefCell<Voice>>> = RefCell::new(Weak::new());
}

#[derive(Default)]
struct Voice {
    stream: Option<world_audio::Stream>,
    failed: bool,
    last: Option<(i32, i32)>,
}

pub(super) struct Track {
    voice: Rc<RefCell<Voice>>,
    sanity: Int,
    scale: f32,
    active: Option<Int>,
    master: Option<Int>,
    music: Option<Int>,
    duck: Option<Int>,
    gain: f32,
    trace: bool,
}

impl Track {
    pub(super) fn bind(ctx: &Ctx, el: &Element, sanity: Int) -> Option<Self> {
        let config = world_systems::config();
        if !config.audio || config.pulse_gain <= 0 {
            return None;
        }
        let voice = TRANSPORT.with(|slot| {
            let mut slot = slot.borrow_mut();
            if let Some(voice) = slot.upgrade() {
                return voice;
            }
            let voice = Rc::new(RefCell::new(Voice::default()));
            *slot = Rc::downgrade(&voice);
            voice
        });
        let sig = |name| int_signal_prop(ctx, el, name);
        Some(Self {
            voice,
            sanity,
            scale: style::f32_prop(el, "sanityScale").unwrap_or(100.).max(1.),
            active: sig("worldActive"),
            master: sig("volStep"),
            music: sig("musicVolume"),
            duck: sig("musicDuck"),
            gain: config.pulse_gain as f32 / 100.,
            trace: std::env::var_os("MOCIDA_WORLD_AUDIO_TRACE").is_some(),
        })
    }

    pub(super) fn update(&self) {
        let read = |s: &Option<Int>, default| s.as_ref().map_or(default, |v| v.borrow().get());
        let slider = |s: &Option<Int>| (read(s, 10).clamp(0, 10) as f32 / 10.).powi(2);
        let stress = (1. - self.sanity.borrow().get() as f32 / self.scale).clamp(0., 1.);
        let gain = if read(&self.active, 1) == 0 || stress == 0. {
            0.
        } else {
            let duck = if read(&self.duck, 0) != 0 { 0.5 } else { 1. };
            self.gain * slider(&self.master) * slider(&self.music) * duck
        };
        let mut voice = self.voice.borrow_mut();
        if voice.stream.is_none() && gain > 0. && !voice.failed {
            voice.stream = world_audio::Stream::open();
            if voice.stream.is_none() {
                eprintln!("[world audio] SDL playback unavailable");
                voice.failed = true;
            }
        }
        if let Some(stream) = &voice.stream {
            stream.set(stress, gain);
            if self.trace {
                let key = ((stress * 10.).round() as i32, (gain * 1000.).round() as i32);
                if voice.last.replace(key) != Some(key) {
                    eprintln!(
                        "[world audio] stress={stress:.3} bpm={:.1} gain={gain:.3}",
                        world_audio::bpm(stress)
                    );
                }
            }
        }
    }
}
