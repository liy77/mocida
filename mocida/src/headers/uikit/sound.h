#ifndef UIKIT_SOUND_H
#define UIKIT_SOUND_H

#include <SDL3/SDL.h>
#include <stdint.h>

/**
 * One-shot audio clip backed by SDL3's audio stream API. Use for
 * UI feedback (button clicks, notifications). Each UISound owns
 * decoded PCM bytes + an audio stream attached to the default
 * output device.
 *
 * Threading: SDL3 audio is callback-free for the simple "push and
 * play" usage we need here; UISound_Play just feeds new data into
 * the stream and resumes it.
 */
typedef struct UISound UISound;

/**
 * Loads a WAV file from disk. Path resolution goes through
 * UIAsset_LoadSurface's same fallback list (CWD, exe dir, exe dir/..)
 * so it works regardless of cwd. Returns NULL on failure.
 */
UISound* UISound_LoadWav(const char* path);

/**
 * Plays the sound once from the start. Calling again while it's
 * still playing restarts it cleanly (the stream is cleared first).
 */
void UISound_Play(UISound* s);

/**
 * Sets the gain (0.0 = silent, 1.0 = original level, > 1.0 amplifies).
 * Internally maps to SDL_SetAudioStreamGain.
 */
void UISound_SetGain(UISound* s, float gain);

/**
 * Playback pitch / speed ratio (1.0 = original). Clamped to a safe SDL range.
 * Maps to SDL_SetAudioStreamFrequencyRatio (Doppler / scrub).
 */
void UISound_SetPitch(UISound* s, float pitch);

/** Plays with stereo balance in [-1, 1]. */
void UISound_PlayPanned(UISound* s, float pan);

/**
 * Stops playback if active and clears any queued bytes.
 */
void UISound_Stop(UISound* s);

/**
 * Returns 1 while audio is still queued; 0 otherwise. Cheap.
 */
int  UISound_IsPlaying(UISound* s);

/** Sample rate in Hz of the loaded clip (0 if unloaded). */
int UISound_SampleRate(const UISound* s);

/** Channel count of the loaded clip (0 if unloaded). */
int UISound_Channels(const UISound* s);

/** Number of PCM frames (samples per channel) in the clip. */
Uint32 UISound_FrameCount(const UISound* s);

/** Clip length in seconds (0 if unloaded / unknown). */
double UISound_DurationSeconds(const UISound* s);

/**
 * Plays from `offset_seconds` (clamped to [0, duration]). Restarts the stream
 * with a PCM slice — suitable for music seek / chart scrubbing.
 */
void UISound_PlayFrom(UISound* s, double offset_seconds);

/**
 * Seconds of PCM still queued on the stream (approximate). Prefer a wall-clock
 * music clock for chart sync; this is a secondary check.
 */
double UISound_QueuedSeconds(const UISound* s);

/** Stream a mono emitter with smoothed stereo gains. Pass restart on the
 * first frame of an event. Returns zero on completion or failure. */
int UISound_Field(UISound* s, float left, float right, int repeat, int restart);

void UISound_Destroy(UISound* s);

#endif // UIKIT_SOUND_H
