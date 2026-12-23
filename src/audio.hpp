#pragma once
#include <SDL2/SDL.h>
#include <vorbis/vorbisfile.h>
#include <vector>
#include <string>
#include <cstdint>
#include <cstring>
#include "ModManager.hpp"

struct SoundEffect {
    std::vector<int16_t> pcm;
    bool loadOgg(const char *path) {
        std::string resolved = g_modManager.ResolveAssetPath(path ? path : "");
        OggVorbis_File vf;
        if (ov_fopen(resolved.c_str(), &vf) != 0) return false;
        char tmp[4096];
        int sec = 0;
        while (true) {
            long r = ov_read(&vf, tmp, sizeof(tmp), 0, 2, 1, &sec);
            if (r <= 0) break;
            size_t oldSize = pcm.size();
            pcm.resize(oldSize + r / 2);
            std::memcpy(pcm.data() + oldSize, tmp, r);
        }
        ov_clear(&vf);
        return !pcm.empty();
    }
};

struct ActiveSfx {
    const SoundEffect *sfx;
    size_t pos;
};

struct OggStreamTrack {
    OggVorbis_File vf;
    bool loaded = false;
    bool mute = false;
    bool loop = false;

    bool open(const char *path, bool shouldLoop = false) {
        close();
        std::string resolved = g_modManager.ResolveAssetPath(path ? path : "");
        if (ov_fopen(resolved.c_str(), &vf) == 0) {
            loaded = true;
            mute = false;
            loop = shouldLoop;
            return true;
        }
        return false;
    }

    void close() {
        if (loaded) {
            ov_clear(&vf);
            loaded = false;
        }
    }
};

struct AudioMixer {
    OggStreamTrack inst;
    OggStreamTrack voices_bf;
    OggStreamTrack voices_dad;
    OggStreamTrack bgm;

    std::vector<ActiveSfx> active_sfx;
    uint64_t song_frames_played = 0;
    bool song_playing = false;
    bool bgm_playing = false;
    float masterVolume = 1.0f;

    void stopAll() {
        SDL_LockAudio();
        song_playing = false;
        bgm_playing = false;
        inst.close();
        voices_bf.close();
        voices_dad.close();
        bgm.close();
        SDL_UnlockAudio();
    }

    void playSfx(const SoundEffect &sfx) {
        if (sfx.pcm.empty()) return;
        SDL_LockAudio();
        active_sfx.push_back({&sfx, 0});
        SDL_UnlockAudio();
    }

    void playBgm(const char *path, bool loop = true) {
        SDL_LockAudio();
        bgm.open(path, loop);
        bgm_playing = bgm.loaded;
        SDL_UnlockAudio();
    }
};

static int read_ogg_chunk(OggStreamTrack &tr, char *buf, int bytes_needed) {
    if (!tr.loaded) return 0;
    int total = 0;
    int sec = 0;
    while (total < bytes_needed) {
        long r = ov_read(&tr.vf, buf + total, bytes_needed - total, 0, 2, 1, &sec);
        if (r <= 0) {
            if (tr.loop) {
                ov_pcm_seek(&tr.vf, 0);
                r = ov_read(&tr.vf, buf + total, bytes_needed - total, 0, 2, 1, &sec);
                if (r <= 0) break;
            } else {
                break;
            }
        }
        total += r;
    }
    return total;
}

inline void audio_mixer_callback(void *userdata, Uint8 *stream, int len) {
    AudioMixer *m = (AudioMixer *)userdata;
    SDL_memset(stream, 0, len);
    if (len > 8192) len = 8192;

    static char b_inst[8192], b_bf[8192], b_dad[8192], b_bgm[8192];
    int16_t *out = (int16_t *)stream;
    int samples = len / 2;

    int r_inst = 0, r_bf = 0, r_dad = 0, r_bgm = 0;
    if (m->song_playing && m->inst.loaded) {
        r_inst = read_ogg_chunk(m->inst, b_inst, len);
        r_bf   = read_ogg_chunk(m->voices_bf, b_bf, len);
        r_dad  = read_ogg_chunk(m->voices_dad, b_dad, len);
        if (r_inst <= 0) {
            m->song_playing = false;
        } else {
            m->song_frames_played += (r_inst / 4);
        }
    }
    if (m->bgm_playing && m->bgm.loaded) {
        r_bgm = read_ogg_chunk(m->bgm, b_bgm, len);
        if (r_bgm <= 0) m->bgm_playing = false;
    }

    int16_t *p_inst = (int16_t *)b_inst;
    int16_t *p_bf   = (int16_t *)b_bf;
    int16_t *p_dad  = (int16_t *)b_dad;
    int16_t *p_bgm  = (int16_t *)b_bgm;

    for (int i = 0; i < samples; i++) {
        int32_t mix = 0;
        if (i * 2 < r_inst) mix += p_inst[i];
        if (i * 2 < r_bf && !m->voices_bf.mute)   mix += p_bf[i];
        if (i * 2 < r_dad && !m->voices_dad.mute) mix += p_dad[i];
        if (i * 2 < r_bgm)  mix += p_bgm[i];

        for (size_t s = 0; s < m->active_sfx.size(); s++) {
            ActiveSfx &as = m->active_sfx[s];
            if (as.pos < as.sfx->pcm.size()) {
                mix += as.sfx->pcm[as.pos++];
            }
        }

        mix = (int32_t)(mix * m->masterVolume);
        if (mix > 32767)  mix = 32767;
        if (mix < -32768) mix = -32768;
        out[i] = (int16_t)mix;
    }

    for (size_t s = 0; s < m->active_sfx.size(); ) {
        if (m->active_sfx[s].pos >= m->active_sfx[s].sfx->pcm.size()) {
            m->active_sfx.erase(m->active_sfx.begin() + s);
        } else {
            s++;
        }
    }
}
