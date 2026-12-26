//! Sample-clocked tension bed. Use `Pulse::render` offline or drive a single
//! `Stream` from the UI. No file I/O, heap allocation or signal reads in the DSP.
use std::f32::consts::TAU;

pub const RATE: usize = 48000;

/// 0 is calm. The heartbeat accelerates and its second sound moves closer to
/// the first. At higher stress a pair of detuned harmonics appears underneath.
#[derive(Default)]
pub struct Pulse {
    stress: f32,
    gain: f32,
    beat: f32,
    breath: f32,
    left: f32,
    right: f32,
}

fn unit(x: f32) -> f32 {
    if x.is_finite() {
        x.clamp(0., 1.)
    } else {
        0.
    }
}

pub fn bpm(stress: f32) -> f32 {
    58. + 78. * unit(stress)
}

// A short downward pitch sweep in a smooth window. The overtone keeps the
// beat audible on speakers with little response below 90 Hz.
fn thump(time: f32, duration: f32, hz: f32) -> f32 {
    if !(0.0..duration).contains(&time) {
        return 0.;
    }
    let t = time / duration;
    let window = 16. * t * t * (1. - t) * (1. - t);
    let phase = TAU * time * (hz + 21. * (1. - t));
    window * (phase.sin() + 0.32 * (2. * phase).sin())
}

impl Pulse {
    /// Fill mono f32 PCM at RATE Hz. Both inputs are normalized. Smooth
    /// sudden changes, including pause and healing, independently of frame rate.
    pub fn render(&mut self, out: &mut [f32], stress: f32, gain: f32) {
        let stress = unit(stress);
        let gain = if stress == 0. { 0. } else { unit(gain) };
        const DT: f32 = 1. / RATE as f32;
        for sample in out {
            self.gain += (gain - self.gain) * (DT / 0.018);
            if gain == 0. && self.gain < 0.0001 {
                self.gain = 0.;
                self.stress = stress;
                *sample = 0.;
                continue;
            }
            self.stress += (stress - self.stress) * (DT / 0.24);
            let s = self.stress;
            let period = 60. / bpm(s);
            let time = self.beat * period;
            let beat =
                thump(time, 0.134, 53. + 8. * s) + 0.62 * thump(time - 0.23 + 0.07 * s, 0.094, 73.);
            self.beat = (self.beat + DT / period).fract();
            self.breath = (self.breath + DT * (0.14 + 0.18 * s)).fract();
            let swell = (TAU * self.breath).sin();
            self.left = (self.left + DT * (113. + 0.7 * swell)).fract();
            self.right = (self.right + DT * (114. + 5. * s)).fract();
            let drone = ((TAU * self.left).sin() + (TAU * self.right).sin())
                * (0.66 + 0.34 * swell)
                * (s - 0.38).max(0.);
            *sample = self.gain * s * (0.105 * beat + 0.024 * drone);
        }
    }
}

// SDL3 is linked by mocida-sys. Bind only the audio functions missing from
// the UI allowlist. Stream input is always mono; SDL converts to the device.
use std::ffi::c_void;
use std::ptr::NonNull;
use std::sync::{
    atomic::{AtomicU32, Ordering},
    Arc,
};

const AUDIO: u32 = 0x10;
const PLAYBACK: u32 = 0xffff_ffff;
#[repr(C)]
struct Spec {
    format: i32,
    channels: i32,
    freq: i32,
}
type Supply = unsafe extern "C" fn(*mut c_void, *mut c_void, i32, i32);
extern "C" {
    fn SDL_InitSubSystem(flags: u32) -> bool;
    fn SDL_QuitSubSystem(flags: u32);
    fn SDL_WasInit(flags: u32) -> u32;
    fn SDL_OpenAudioDeviceStream(
        id: u32,
        spec: *const Spec,
        cb: Supply,
        data: *mut c_void,
    ) -> *mut c_void;
    fn SDL_ResumeAudioStreamDevice(stream: *mut c_void) -> bool;
    fn SDL_PutAudioStreamData(stream: *mut c_void, data: *const c_void, bytes: i32) -> bool;
    fn SDL_DestroyAudioStream(stream: *mut c_void);
}

struct Callback {
    pulse: Pulse,
    controls: Arc<AtomicU32>,
}

unsafe extern "C" fn supply(data: *mut c_void, stream: *mut c_void, mut needed: i32, _: i32) {
    // SDL holds the stream lock for each callback. Only this thread accesses
    // the synthesizer; the UI publishes both parameters in one atomic write.
    let state = unsafe { &mut *data.cast::<Callback>() };
    let value = state.controls.load(Ordering::Relaxed);
    let stress = (value >> 16) as f32 / 65535.;
    let gain = (value & 65535) as f32 / 65535.;
    let mut block = [0.; 512];
    while needed > 0 {
        let n = (1 + (needed - 1) as usize / 4).min(block.len());
        state.pulse.render(&mut block[..n], stress, gain);
        let bytes = n as i32 * 4;
        if !unsafe { SDL_PutAudioStreamData(stream, block.as_ptr().cast(), bytes) } {
            break;
        }
        needed -= bytes;
    }
}

/// Owns an SDL playback device and callback. Keep alive across view rebuilds
/// and drop before closing the application.
pub struct Stream {
    handle: NonNull<c_void>,
    data: NonNull<Callback>,
    controls: Arc<AtomicU32>,
}

impl Stream {
    pub fn open() -> Option<Self> {
        let spec = Spec {
            format: if cfg!(target_endian = "little") {
                0x8120
            } else {
                0x9120
            },
            channels: 1,
            freq: RATE as i32,
        };
        if !unsafe { SDL_InitSubSystem(AUDIO) } {
            return None;
        }
        let controls = Arc::new(AtomicU32::new(0));
        let data = NonNull::from(Box::leak(Box::new(Callback {
            pulse: Pulse::default(),
            controls: Arc::clone(&controls),
        })));
        let raw =
            unsafe { SDL_OpenAudioDeviceStream(PLAYBACK, &spec, supply, data.as_ptr().cast()) };
        let Some(handle) = NonNull::new(raw) else {
            unsafe {
                drop(Box::from_raw(data.as_ptr()));
                SDL_QuitSubSystem(AUDIO);
            }
            return None;
        };
        let stream = Self {
            handle,
            data,
            controls,
        };
        unsafe { SDL_ResumeAudioStreamDevice(handle.as_ptr()) }.then_some(stream)
    }

    pub fn set(&self, stress: f32, gain: f32) {
        let pack = |v| (unit(v) * 65535.).round() as u32;
        self.controls
            .store((pack(stress) << 16) | pack(gain), Ordering::Relaxed);
    }
}

impl Drop for Stream {
    fn drop(&mut self) {
        // Destroy waits for the callback before releasing the stream. Global
        // SDL shutdown may already have destroyed all devices during app exit.
        unsafe {
            if SDL_WasInit(AUDIO) != 0 {
                SDL_DestroyAudioStream(self.handle.as_ptr());
                SDL_QuitSubSystem(AUDIO);
            }
            drop(Box::from_raw(self.data.as_ptr()));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn intensity_and_recovery() {
        let mut pulse = Pulse::default();
        let mut buffer = vec![0.; RATE * 3];
        let rms = |buf: &[f32]| (buf.iter().map(|x| x * x).sum::<f32>() / buf.len() as f32).sqrt();
        pulse.render(&mut buffer, 0., 1.);
        assert_eq!(rms(&buffer), 0.);
        pulse.render(&mut buffer, 0.35, 1.);
        let quiet = rms(&buffer[RATE..]);
        pulse.render(&mut buffer, 1., 1.);
        assert!(quiet > 0.001 && rms(&buffer[RATE..]) > 2. * quiet);
        assert!(buffer.iter().all(|v| v.abs() < 0.18));
        assert!(bpm(pulse.stress) > 135.);
        pulse.render(&mut buffer, 1., 0.);
        assert_eq!(rms(&buffer[RATE / 4..]), 0.);
        pulse.render(&mut buffer, 0.5, f32::NAN);
        assert_eq!(rms(&buffer), 0.);
    }

    #[test]
    fn output_does_not_depend_on_block_size() {
        let mut expected = vec![0.; RATE];
        let mut split = expected.clone();
        Pulse::default().render(&mut expected, 0.87, 0.65);
        let mut pulse = Pulse::default();
        for chunk in split.chunks_mut(257) {
            pulse.render(chunk, 0.87, 0.65);
        }
        assert_eq!(expected, split);
    }
}
