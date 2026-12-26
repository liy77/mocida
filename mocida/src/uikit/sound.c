#include <uikit/sound.h>
#include <uikit/debug.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

/**
 * Decoded audio sample plus its playback stream. Created from a WAV
 * file via UISound_Load; played non-blocking through SDL's default
 * audio device.
 */
struct UISound {
    Uint8*           pcm;     /**< Decoded PCM data (heap-owned via SDL_LoadWAV). */
    Uint32           pcmLen;  /**< Length of `pcm` in bytes. */
    SDL_AudioSpec    spec;    /**< Audio format of the loaded sample. */
    SDL_AudioStream* stream;  /**< Stream bound to the default playback device. */
    Uint8* stereoPcm;
    float* pannedPcm;
    int stereoLength;
    bool stereoSource;
    float* fieldPCM;
    int fieldPos, fieldFrames;
    float fieldGain[2], fieldGoal[2];
    bool fieldRunning, fieldRepeat;
    unsigned         epoch;   /**< UIAudio__Epoch() when `stream` was opened. */
};

// SDL_Quit frees every audio stream, and SDL_DestroyAudioStream does not
// validate its argument, so anything outliving the app (a sound captured
// by a callback, a Rust handle dropped after App) must not touch its
// stream again. UIApp_Destroy bumps the epoch right before SDL_Quit.
static unsigned g_audioEpoch = 1;

unsigned UIAudio__Epoch(void) { return g_audioEpoch; }
void UIAudio__Invalidate(void) { g_audioEpoch++; }

static int StreamAlive(SDL_AudioStream* stream, unsigned epoch) {
    return stream && epoch == g_audioEpoch && (SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO);
}

// Path candidates mirror UIAsset_LoadSurface: cwd, exe dir, exe dir/..
// Audio uses SDL_LoadWAV directly so we can't reuse the helper - the
// API takes a path, not a stream.
#define SOUND_PATH_BUF 1024

static int LoadWavCandidate(const char* path, SDL_AudioSpec* spec,
                            Uint8** out, Uint32* outLen) {
    if (!path) return 0;
    return SDL_LoadWAV(path, spec, out, outLen) ? 1 : 0;
}

static int TryLoadWav(const char* path, SDL_AudioSpec* spec,
                      Uint8** out, Uint32* outLen) {
    if (LoadWavCandidate(path, spec, out, outLen)) return 1;

#if defined(MOCIDA_WEB)
    /* MEMFS is rooted at "/". Boot stages "/assets/….wav". Relative
       tickSound paths must also try the absolute form (same as asset.c). */
    if (path[0] != '/' && path[0] != '\\') {
        char abs[SOUND_PATH_BUF];
        int n = snprintf(abs, sizeof(abs), "/%s", path);
        if (n > 0 && n < (int)sizeof(abs) &&
            LoadWavCandidate(abs, spec, out, outLen)) return 1;
    }
#else
    /* Project root from the host (Play / game preview). Relative
       assets/audio/*.wav resolve here even if the process CWD is wrong. */
    {
        const char* root = SDL_getenv("MOCIDA_ASSET_ROOT");
        if (root && root[0] && path[0] != '/' && path[0] != '\\'
            && !(path[0] && path[1] == ':')) {
            char buf[SOUND_PATH_BUF];
            int n = snprintf(buf, sizeof(buf), "%s/%s", root, path);
            if (n > 0 && n < (int)sizeof(buf) &&
                LoadWavCandidate(buf, spec, out, outLen)) return 1;
#ifdef _WIN32
            n = snprintf(buf, sizeof(buf), "%s\\%s", root, path);
            if (n > 0 && n < (int)sizeof(buf) &&
                LoadWavCandidate(buf, spec, out, outLen)) return 1;
#endif
        }
    }
    const char* base = SDL_GetBasePath();
    if (base) {
        char buf[SOUND_PATH_BUF];
        int n = snprintf(buf, sizeof(buf), "%s%s", base, path);
        if (n > 0 && n < (int)sizeof(buf) &&
            LoadWavCandidate(buf, spec, out, outLen)) return 1;

        n = snprintf(buf, sizeof(buf), "%s../%s", base, path);
        if (n > 0 && n < (int)sizeof(buf) &&
            LoadWavCandidate(buf, spec, out, outLen)) return 1;
    }
#endif
    return 0;
}

UISound* UISound_LoadWav(const char* path) {
    if (!path) return NULL;

    // Ensure audio subsystem is initialised on first use.
    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            UI_ERROR(UI_CAT_SOUND, "SDL_INIT_AUDIO failed: %s", SDL_GetError());
            return NULL;
        }
    }

    UISound* s = (UISound*)calloc(1, sizeof(UISound));
    if (!s) return NULL;

    if (!TryLoadWav(path, &s->spec, &s->pcm, &s->pcmLen)) {
        UI_ERROR(UI_CAT_SOUND, "could not load '%s'", path);
        free(s);
        return NULL;
    }

    // Open an audio stream on the default playback device with the
    // file's source format. SDL handles conversion to the device's
    // native format internally.
    s->stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
        &s->spec, NULL, NULL);
    if (!s->stream) {
        UI_ERROR(UI_CAT_SOUND, "SDL_OpenAudioDeviceStream failed: %s",
                SDL_GetError());
        SDL_free(s->pcm);
        free(s);
        return NULL;
    }
    s->epoch = g_audioEpoch;
    return s;
}

// A field voice owns its stream until Stop. SDL holds the stream lock while
// invoking this callback. Feed only the requested frames, including wraparound.
static void SDLCALL FieldSupply(void* data, SDL_AudioStream* stream, int needed, int total) {
    (void)total;
    UISound* s = data;
    float block[512 * 2];
    const int stride = 2 * (int)sizeof(float);
    const float slew = 1.f / (1.f + .014f * s->spec.freq);
    while (needed > 0) {
        if (s->fieldPos == s->fieldFrames) {
            if (!s->fieldRepeat) return;
            s->fieldPos = 0;
        }
        int n = SDL_min(512, 1 + (needed - 1) / stride);
        n = SDL_min(n, s->fieldFrames - s->fieldPos);
        for (int i = 0; i < n; ++i) {
            float v = s->fieldPCM[s->fieldPos++];
            for (int ch = 0; ch < 2; ++ch) {
                s->fieldGain[ch] += slew * (s->fieldGoal[ch] - s->fieldGain[ch]);
                block[2*i+ch] = v * s->fieldGain[ch];
            }
        }
        if (!SDL_PutAudioStreamData(stream, block, n * stride)) return;
        needed -= n * stride;
    }
}

static void FieldDetach(UISound* s) {
    if (!s->fieldRunning) return;
    SDL_SetAudioStreamGetCallback(s->stream, NULL, NULL);
    s->fieldRunning = false;
}

int UISound_Field(UISound* s, float left, float right, int repeat, int restart) {
    if (!s || !StreamAlive(s->stream, s->epoch)) return 0;
    if (!s->fieldPCM) {
        SDL_AudioSpec mono = { SDL_AUDIO_F32, 1, s->spec.freq };
        Uint8* output = NULL;
        int bytes = 0;
        if (!SDL_ConvertAudioSamples(&s->spec, s->pcm, (int)s->pcmLen,
                                     &mono, &output, &bytes) || bytes < 4) {
            SDL_free(output);
            return 0;
        }
        s->fieldPCM = (float*)output;
        s->fieldFrames = bytes / (int)sizeof(float);
    }
    bool start = restart || !s->fieldRunning;
    if (start) {
        FieldDetach(s);
        SDL_ClearAudioStream(s->stream);
        SDL_AudioSpec stereo = { SDL_AUDIO_F32, 2, s->spec.freq };
        if (!SDL_SetAudioStreamFormat(s->stream, &stereo, NULL)) return 0;
        s->stereoSource = true;
        s->fieldRepeat = repeat != 0;
        s->fieldPos = 0;
        s->fieldGain[0] = repeat ? 0.f : left;
        s->fieldGain[1] = repeat ? 0.f : right;
    }
    if (!SDL_LockAudioStream(s->stream)) return 0;
    s->fieldGoal[0] = left;
    s->fieldGoal[1] = right;
    bool done = !s->fieldRepeat && s->fieldPos == s->fieldFrames;
    SDL_UnlockAudioStream(s->stream);
    if (start) {
        if (!SDL_SetAudioStreamGetCallback(s->stream, FieldSupply, s)) return 0;
        s->fieldRunning = true;
        SDL_ResumeAudioStreamDevice(s->stream);
    }
    if (done && SDL_GetAudioStreamQueued(s->stream) == 0) {
        UISound_Stop(s);
        return 0;
    }
    return 1;
}

void UISound_Play(UISound* s) {
    if (!s || !StreamAlive(s->stream, s->epoch) || !s->pcm) return;
    FieldDetach(s);
    // Clear anything still queued so a rapid re-trigger restarts cleanly.
    SDL_ClearAudioStream(s->stream);
    if (s->stereoSource) {
        if (!SDL_SetAudioStreamFormat(s->stream, &s->spec, NULL)) return;
        s->stereoSource = false;
    }
    SDL_PutAudioStreamData(s->stream, s->pcm, (int)s->pcmLen);
    SDL_ResumeAudioStreamDevice(s->stream);
}

void UISound_PlayPanned(UISound* s, float pan) {
    if (!s || !StreamAlive(s->stream, s->epoch)) return;
    FieldDetach(s);
    SDL_AudioSpec stereo = {SDL_AUDIO_F32, 2, s->spec.freq};
    if (!s->stereoPcm) {
        if (!SDL_ConvertAudioSamples(&s->spec, s->pcm, (int)s->pcmLen, &stereo,
                                    &s->stereoPcm, &s->stereoLength)) {
            UISound_Play(s);
            return;
        }
        s->pannedPcm = SDL_malloc(s->stereoLength);
        if (!s->pannedPcm) {
            SDL_free(s->stereoPcm);
            s->stereoPcm = NULL;
            UISound_Play(s);
            return;
        }
    }
    SDL_ClearAudioStream(s->stream);
    if (!s->stereoSource) {
        if (!SDL_SetAudioStreamFormat(s->stream, &stereo, NULL)) {
            UISound_Play(s);
            return;
        }
        s->stereoSource = true;
    }
    const float angle = (SDL_clamp(pan, -1.0f, 1.0f) + 1.0f) * 0.78539816f;
    const float left = cosf(angle), right = sinf(angle);
    const float* src = (const float*)s->stereoPcm;
    for (size_t i = 0; i + 1 < (size_t)s->stereoLength / sizeof(float); i += 2) {
        s->pannedPcm[i] = src[i] * left;
        s->pannedPcm[i + 1] = src[i + 1] * right;
    }
    SDL_PutAudioStreamData(s->stream, s->pannedPcm, s->stereoLength);
    SDL_ResumeAudioStreamDevice(s->stream);
}

void UISound_SetGain(UISound* s, float gain) {
    if (!s || !StreamAlive(s->stream, s->epoch)) return;
    if (gain < 0.0f) gain = 0.0f;
    SDL_SetAudioStreamGain(s->stream, gain);
}

void UISound_SetPitch(UISound* s, float pitch) {
    if (!s || !StreamAlive(s->stream, s->epoch)) return;
    if (pitch < 0.25f) pitch = 0.25f;
    if (pitch > 4.0f) pitch = 4.0f;
    SDL_SetAudioStreamFrequencyRatio(s->stream, pitch);
}

void UISound_Stop(UISound* s) {
    if (!s || !StreamAlive(s->stream, s->epoch)) return;
    FieldDetach(s);
    SDL_ClearAudioStream(s->stream);
    SDL_PauseAudioStreamDevice(s->stream);
}

int UISound_IsPlaying(UISound* s) {
    if (!s || !StreamAlive(s->stream, s->epoch)) return 0;
    return SDL_GetAudioStreamAvailable(s->stream) > 0 ? 1 : 0;
}

static int BytesPerFrame(const SDL_AudioSpec* spec) {
    if (!spec || spec->freq <= 0 || spec->channels <= 0) return 0;
    return (int)SDL_AUDIO_FRAMESIZE(*spec);
}

int UISound_SampleRate(const UISound* s) {
    if (!s) return 0;
    return s->spec.freq;
}

int UISound_Channels(const UISound* s) {
    if (!s) return 0;
    return (int)s->spec.channels;
}

Uint32 UISound_FrameCount(const UISound* s) {
    int bpf;
    if (!s || !s->pcm) return 0;
    bpf = BytesPerFrame(&s->spec);
    if (bpf <= 0) return 0;
    return s->pcmLen / (Uint32)bpf;
}

double UISound_DurationSeconds(const UISound* s) {
    Uint32 frames;
    if (!s || s->spec.freq <= 0) return 0.0;
    frames = UISound_FrameCount(s);
    return (double)frames / (double)s->spec.freq;
}

void UISound_PlayFrom(UISound* s, double offset_seconds) {
    int bpf;
    Uint32 frames;
    Uint32 start_frame;
    Uint32 byte_off;
    Uint32 remain;
    if (!s || !StreamAlive(s->stream, s->epoch) || !s->pcm) return;
    FieldDetach(s);
    bpf = BytesPerFrame(&s->spec);
    if (bpf <= 0 || s->spec.freq <= 0) {
        UISound_Play(s);
        return;
    }
    frames = UISound_FrameCount(s);
    if (offset_seconds < 0.0) offset_seconds = 0.0;
    start_frame = (Uint32)(offset_seconds * (double)s->spec.freq);
    if (start_frame >= frames) {
        UISound_Stop(s);
        return;
    }
    byte_off = start_frame * (Uint32)bpf;
    if (byte_off >= s->pcmLen) {
        UISound_Stop(s);
        return;
    }
    remain = s->pcmLen - byte_off;
    SDL_ClearAudioStream(s->stream);
    SDL_PutAudioStreamData(s->stream, s->pcm + byte_off, (int)remain);
    SDL_ResumeAudioStreamDevice(s->stream);
}

double UISound_QueuedSeconds(const UISound* s) {
    int bpf;
    int avail;
    if (!s || !StreamAlive(s->stream, s->epoch) || s->spec.freq <= 0) return 0.0;
    bpf = BytesPerFrame(&s->spec);
    if (bpf <= 0) return 0.0;
    avail = SDL_GetAudioStreamAvailable(s->stream);
    if (avail <= 0) return 0.0;
    return ((double)avail / (double)bpf) / (double)s->spec.freq;
}

void UISound_Destroy(UISound* s) {
    if (!s) return;
    if (StreamAlive(s->stream, s->epoch)) SDL_DestroyAudioStream(s->stream);
    if (s->pcm)    SDL_free(s->pcm);
    SDL_free(s->stereoPcm);
    SDL_free(s->pannedPcm);
    SDL_free(s->fieldPCM);
    free(s);
}
