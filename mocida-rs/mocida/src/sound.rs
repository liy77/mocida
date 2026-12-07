//! `UISound` — audio clip with optional seek (music / chart sync).

use std::ffi::CString;

use mocida_sys as sys;

use crate::error::{Error, Result};

/// Audio clip backed by SDL3's audio stream API.
///
/// One-shots use [`Sound::play`]. Looping chart music uses [`Sound::play_from`]
/// plus a wall-clock music clock on the game side for low-drift timing.
pub struct Sound {
    ptr: *mut sys::UISound,
}

impl Sound {
    /// Loads a WAV file from disk.
    pub fn load_wav(path: &str) -> Result<Self> {
        let c = CString::new(path)?;
        let ptr = unsafe { sys::UISound_LoadWav(c.as_ptr()) };
        if ptr.is_null() {
            return Err(Error::Null("UISound_LoadWav"));
        }
        Ok(Self { ptr })
    }

    /// Plays from the start. Calling again while playing restarts.
    pub fn play(&mut self) {
        unsafe { sys::UISound_Play(self.ptr) };
    }

    /// Plays with stereo balance (-1 left, +1 right).
    pub fn play_panned(&mut self, pan: f32) {
        unsafe { sys::UISound_PlayPanned(self.ptr, pan) };
    }

    /// Plays from `offset_seconds` (clamped). For music seek / scrubbing.
    pub fn play_from(&mut self, offset_seconds: f64) {
        unsafe { sys::UISound_PlayFrom(self.ptr, offset_seconds) };
    }

    /// Sets the gain (0.0 = silent, 1.0 = original, >1.0 amplifies).
    pub fn set_gain(&mut self, gain: f32) {
        unsafe { sys::UISound_SetGain(self.ptr, gain) };
    }

    /// Playback pitch / speed ratio (`1.0` = original). Uses SDL frequency ratio.
    pub fn set_pitch(&mut self, pitch: f32) {
        unsafe { sys::UISound_SetPitch(self.ptr, pitch) };
    }

    /// Stops playback and clears the queue.
    pub fn stop(&mut self) {
        unsafe { sys::UISound_Stop(self.ptr) };
    }

    /// True while audio is still queued.
    pub fn is_playing(&self) -> bool {
        unsafe { sys::UISound_IsPlaying(self.ptr) != 0 }
    }

    /// Sample rate in Hz (0 if unknown).
    pub fn sample_rate(&self) -> i32 {
        unsafe { sys::UISound_SampleRate(self.ptr) }
    }

    /// Channel count (0 if unknown).
    pub fn channels(&self) -> i32 {
        unsafe { sys::UISound_Channels(self.ptr) }
    }

    /// PCM frame count (samples per channel).
    pub fn frame_count(&self) -> u32 {
        unsafe { sys::UISound_FrameCount(self.ptr) }
    }

    /// Clip length in seconds.
    pub fn duration_secs(&self) -> f64 {
        unsafe { sys::UISound_DurationSeconds(self.ptr) }
    }

    /// Approximate seconds still queued on the device stream.
    pub fn queued_secs(&self) -> f64 {
        unsafe { sys::UISound_QueuedSeconds(self.ptr) }
    }

    /// Borrow the raw `UISound*`.
    #[inline]
    pub fn as_ptr(&self) -> *mut sys::UISound {
        self.ptr
    }
}

impl Drop for Sound {
    fn drop(&mut self) {
        if !self.ptr.is_null() {
            unsafe { sys::UISound_Destroy(self.ptr) };
        }
    }
}
