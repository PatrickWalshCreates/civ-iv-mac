// SPDX-License-Identifier: GPL-3.0-or-later
// Miles Sound System calls and the part of DirectSound that Bink needs, over one mixer. macOS decodes the files (WAV, MP3).
#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>
#include "win.h"
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
using std::shared_ptr;

struct Pcm { std::vector<int16_t> d; std::atomic<int64_t> have{0}; std::atomic<bool> done{false}, stop{false}; int64_t total = 0; int ch = 2; double rate = 44100; };
enum { FREE = 1, DONE = 2, PLAYING = 4, STOPPED = 8 };
struct Voice {
    bool used = false, stream = false; std::atomic<int> state{DONE}; shared_ptr<Pcm> pcm; double pos = 0; float vol = 1, pan = 0.5f, dry = 1, wet = 0; double rate = 44100; int loops = 1, left = 1;
    bool is3d = false; float p[3] = {}, dmin = 1, dmax = 10000; float gl = 0, gr = 0; bool ramp = false; u32 cb = 0, scb = 0, user = 0; std::atomic<int> ended{0}; u32 h = 0, ds = 0; bool named = false;
    u32 mem = 0, size = 0; bool dsloop = false; int bits = 16;     // a DirectSound buffer: guest memory
};
static std::mutex mx; static std::vector<Voice *> voices; static float ear[3], face_[3] = {0, 0, 1}, up_[3] = {0, 1, 0}, distf = 1, roll = 1; static bool running; static double out_rate = 44100;

static OSStatus mix(void *, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 n, AudioBufferList *io) {
    float *L = (float *)io->mBuffers[0].mData, *R = (float *)io->mBuffers[1].mData; memset(L, 0, 4 * n); memset(R, 0, 4 * n); std::lock_guard<std::mutex> g(mx);
    for (Voice *v : voices) {
        if (!v->used || v->state != PLAYING) continue;
        float a = powf(std::max(0.f, v->vol), 10.f / 6), pn = v->pan;
        if (v->ds) a = v->vol;
        if (v->is3d) {
            float d[3], q = 0; for (int k = 0; k < 3; k++) { d[k] = v->p[k] - ear[k]; q += d[k] * d[k]; } q = sqrtf(q); float mn = std::max(v->dmin, 1e-3f); if (q >= v->dmax) a = 0; else if (q > mn) a *= mn / (mn + roll * (q - mn));
            float r[3] = {up_[1] * face_[2] - up_[2] * face_[1], up_[2] * face_[0] - up_[0] * face_[2], up_[0] * face_[1] - up_[1] * face_[0]}; float s = q > 1e-4f ? (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / q : 0; if (q < mn) s *= q / mn; pn = 0.5f + 0.4f * s;
        }
        float tl = a * std::min(1.f, 2 * (1 - pn)), tr = a * std::min(1.f, 2 * pn); if (!v->ramp) v->gl = tl, v->gr = tr, v->ramp = true; float il = (tl - v->gl) / n, ir = (tr - v->gr) / n; double step = v->rate / out_rate;
        if (v->ds) {
            int ch = v->pcm->ch, fb = ch * v->bits / 8; int64_t N = v->size / fb; const u8 *m = M + v->mem;
            for (UInt32 k = 0; k < n; k++) { int64_t i = (int64_t)v->pos; if (i >= N) { if (!v->dsloop) { v->state = DONE; break; } v->pos -= N; i = (int64_t)v->pos; } auto s = [&](int c) { return v->bits == 16 ? ((int16_t *)m)[i * ch + c] / 32768.f : (m[i * ch + c] - 128) / 128.f; }; float x = s(0), y = ch > 1 ? s(1) : x; L[k] += x * (v->gl += il); R[k] += y * (v->gr += ir); v->pos += step; }
            continue;
        }
        Pcm *p = v->pcm.get(); if (!p) { v->state = DONE; v->ended++; continue; } const int16_t *s = p->d.data(); int ch = p->ch;
        for (UInt32 k = 0; k < n; k++) {
            int64_t have = p->have, i = (int64_t)v->pos; if (i >= have) { if (!p->done) break; if (have > 0 && v->left != 1) { if (v->left > 1) v->left--; v->pos -= have; if (v->pos < 0 || v->pos >= have) v->pos = 0; i = (int64_t)v->pos; } else { v->state = DONE; v->ended++; break; } }
            float f = (float)(v->pos - i); int64_t j = i + 1 < have ? i + 1 : i; float x = s[i * ch] + (s[j * ch] - s[i * ch]) * f, y = ch > 1 ? s[i * ch + 1] + (s[j * ch + 1] - s[i * ch + 1]) * f : x; L[k] += x / 32768 * (v->gl += il); R[k] += y / 32768 * (v->gr += ir); v->pos += step;
        }
    }
    for (UInt32 k = 0; k < n; k++) { auto lim = [](float x) { float a = fabsf(x); return a < 0.9f ? x : copysignf(0.9f + 0.1f * tanhf((a - 0.9f) * 10), x); }; L[k] = lim(L[k]); R[k] = lim(R[k]); }
    return 0;
}
static void start_mixer() {
    if (running) return; running = true; if (env("CIV_NOSOUND")) return; AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple}; AudioComponent c = AudioComponentFindNext(NULL, &d); AudioUnit u; if (!c || AudioComponentInstanceNew(c, &u)) return;
    AudioStreamBasicDescription f = {44100, kAudioFormatLinearPCM, kAudioFormatFlagIsFloat | kAudioFormatFlagIsNonInterleaved | kAudioFormatFlagIsPacked, 4, 1, 4, 2, 32}; AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f); AURenderCallbackStruct r = {mix, NULL}; AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &r, sizeof r); if (AudioUnitInitialize(u) || AudioOutputUnitStart(u)) logf_("[sound] no output");
}
// ---- decoding
struct Mem { NSData *d; };
static OSStatus rd(void *x, SInt64 at, UInt32 n, void *b, UInt32 *got) { NSData *d = (__bridge NSData *)x; SInt64 l = (SInt64)d.length; *got = at >= l ? 0 : (UInt32)std::min<SInt64>(n, l - at); memcpy(b, (u8 *)d.bytes + at, *got); return 0; }
static SInt64 sz(void *x) { return ((__bridge NSData *)x).length; }
static shared_ptr<Pcm> decode(NSData *data, const char *name, bool later) {
    auto p = std::make_shared<Pcm>(); size_t l = strlen(name); bool mp3 = l > 4 && !strcasecmp(name + l - 4, ".mp3"); if (data.length > 4 && !memcmp(data.bytes, "RIFF", 4)) mp3 = false; else if (data.length > 2 && (!memcmp(data.bytes, "ID3", 3) || (((u8 *)data.bytes)[0] == 0xff && ((u8 *)data.bytes)[1] >= 0xe0))) mp3 = true;
    AudioFileID af; ExtAudioFileRef x; OSStatus e = AudioFileOpenWithCallbacks((__bridge void *)data, rd, NULL, sz, NULL, mp3 ? kAudioFileMP3Type : kAudioFileWAVEType, &af); if (e) { logf_("[sound] cannot open %s (%d)", name, (int)e); return nullptr; } if (ExtAudioFileWrapAudioFileID(af, false, &x)) { AudioFileClose(af); return nullptr; }
    AudioStreamBasicDescription f = {}, c = {}; UInt32 n = sizeof f; ExtAudioFileGetProperty(x, kExtAudioFileProperty_FileDataFormat, &n, &f); p->ch = f.mChannelsPerFrame > 1 ? 2 : 1; p->rate = f.mSampleRate; c = {f.mSampleRate, kAudioFormatLinearPCM, kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked, (UInt32)2 * p->ch, 1, (UInt32)2 * p->ch, (UInt32)p->ch, 16}; ExtAudioFileSetProperty(x, kExtAudioFileProperty_ClientDataFormat, sizeof c, &c); SInt64 fr = 0; n = sizeof fr; ExtAudioFileGetProperty(x, kExtAudioFileProperty_FileLengthFrames, &n, &fr); p->total = fr; p->d.resize((fr + 8192) * p->ch);
    auto run = [p, x, af, data] { int64_t at = 0; for (;;) { UInt32 k = 16384; int64_t room = (int64_t)p->d.size() / p->ch - at; if (room < k) k = (UInt32)room; if (!k || p->stop) break; AudioBufferList b = {1, {{(UInt32)p->ch, k * 2 * p->ch, p->d.data() + at * p->ch}}}; if (ExtAudioFileRead(x, &k, &b) || !k) break; at += k; p->have = at; } p->done = true; p->total = at; ExtAudioFileDispose(x); AudioFileClose(af); (void)data.length; };
    if (later) dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ run(); }); else run(); return p;
}
// ---- the end of a sound, told to the program on a thread of its own
static void *teller(void *) {
    guest_lock(); cur = ctx_new(1 << 20);
    for (;;) { UNLOCKED(usleep(8000)); for (size_t k = 0; k < voices.size(); k++) { Voice *v = voices[k]; if (!v->ended || !v->used) continue; v->ended = 0; if (v->scb) guest_call(v->scb, 1, v->h); if (v->cb) guest_call(v->cb, 1, v->h); } }
}
static Voice *voice_new() { static bool t; if (!t) { t = true; start_mixer(); pthread_t th; pthread_create(&th, NULL, teller, NULL); } std::lock_guard<std::mutex> g(mx); for (Voice *v : voices) if (!v->used) { u32 h = v->h; v->~Voice(); new (v) Voice; v->h = h; v->used = true; return v; } Voice *v = new Voice; v->used = true; v->h = galloc(64); w32(v->h, (u32)voices.size()); voices.push_back(v); return v; }
static Voice *V(u32 h) { if (!h) return nullptr; u32 k = r32(h); return k < voices.size() && voices[k]->h == h ? voices[k] : nullptr; }
#define LOCK std::lock_guard<std::mutex> g_(mx)
#define AIL(N, K) API(mss32, AIL_##N, K)
#define VV Voice *v = V(a[0]); if (!v) return 0
static u32 dig, dsobj; static u32 prefs[64];
AIL(startup, 0) { return 1; }
AIL(shutdown, 0) { return 0; }
AIL(set_redist_directory, 1) { return a[0]; }
AIL(set_preference, 2) { u32 o = prefs[a[0] & 63]; prefs[a[0] & 63] = a[1]; return o; }
AIL(mem_use_malloc, 1) { return 0; }
AIL(mem_use_free, 1) { return 0; }
AIL(last_error, 0) { static u32 s; if (!s) s = gstr(""); return s; }
AIL(open_digital_driver, 4) { if (!dig) dig = galloc(256); return dig; }
AIL(close_digital_driver, 1) { LOCK; for (Voice *v : voices) if (!v->ds) v->state = DONE; return 0; }
AIL(allocate_sample_handle, 1) { return voice_new()->h; }
AIL(release_sample_handle, 1) { VV; LOCK; v->state = DONE; if (v->pcm) v->pcm->stop = true; v->pcm = nullptr; v->used = false; return 0; }
AIL(init_sample, 1) { VV; LOCK; v->state = DONE; v->pcm = nullptr; v->vol = 1; v->pan = .5f; v->is3d = false; v->loops = v->left = 1; return 1; }
AIL(set_named_sample_file, 5) {                              // sample, name's ending, data, size, block
    VV; u32 n = a[3]; const u8 *d = (u8 *)P(a[2]); if (!d) return 0; if ((i32)n <= 0 && !memcmp(d, "RIFF", 4)) n = *(u32 *)(d + 4) + 8; auto p = decode([NSData dataWithBytes:d length:n], a[1] ? S(a[1]) : "", false); if (!p) return 0; LOCK; v->state = DONE; v->pcm = p; v->pos = 0; v->rate = p->rate; v->loops = v->left = 1; v->ended = 0; return 1;
}
AIL(start_sample, 1) { VV; LOCK; if (!v->pcm) return 0; v->pos = 0; v->left = v->loops; v->ramp = false; v->ended = 0; v->state = PLAYING; return 0; }
AIL(stop_sample, 1) { VV; LOCK; if (v->state == PLAYING) v->state = STOPPED; return 0; }
AIL(resume_sample, 1) { VV; LOCK; if (v->state == STOPPED) v->state = PLAYING; return 0; }
AIL(end_sample, 1) { VV; LOCK; if (v->state != DONE) { v->state = DONE; v->ended++; } return 0; }
AIL(sample_status, 1) { VV; return v->state; }
AIL(set_sample_playback_rate, 2) { VV; v->rate = (i32)a[1]; return 0; }
AIL(sample_playback_rate, 1) { VV; return (u32)v->rate; }
AIL(set_sample_volume_pan, 3) { VV; v->vol = F(a[1]); v->pan = F(a[2]); return 0; }
AIL(sample_volume_pan, 3) { VV; if (a[1]) wf(a[1], v->vol); if (a[2]) wf(a[2], v->pan); return 0; }
AIL(set_sample_loop_count, 2) { VV; v->loops = v->left = a[1]; return 0; }
AIL(sample_loop_count, 1) { VV; return v->left; }
AIL(set_sample_position, 2) { VV; LOCK; if (v->pcm) v->pos = a[1] / (2 * v->pcm->ch); return 0; }
AIL(sample_position, 1) { VV; return v->pcm ? (u32)v->pos * 2 * v->pcm->ch : 0; }
static void ms(Voice *v, u32 t, u32 k) { double r = v->pcm ? v->pcm->rate : 44100; if (t) w32(t, v->pcm ? (u32)(v->pcm->total * 1000.0 / r) : 0); if (k) w32(k, (u32)(v->pos * 1000 / r)); }
AIL(sample_ms_position, 3) { VV; ms(v, a[1], a[2]); return 0; }
AIL(set_sample_ms_position, 2) { VV; LOCK; if (v->pcm) v->pos = a[1] / 1000.0 * v->pcm->rate; return 0; }
AIL(set_sample_reverb_levels, 3) { VV; v->dry = F(a[1]); v->wet = F(a[2]); return 0; }
AIL(sample_reverb_levels, 3) { VV; if (a[1]) wf(a[1], v->dry); if (a[2]) wf(a[2], v->wet); return 0; }
AIL(set_sample_3D_position, 4) { VV; LOCK; v->is3d = true; for (int k = 0; k < 3; k++) v->p[k] = F(a[1 + k]); return 0; }
AIL(set_sample_3D_distances, 4) { VV; v->dmax = F(a[1]); v->dmin = F(a[2]); return 0; }
AIL(set_sample_3D_velocity_vector, 4) { return 0; }
AIL(set_sample_3D_orientation, 7) { return 0; }
AIL(set_sample_3D_cone, 4) { return 0; }
AIL(set_listener_3D_position, 4) { LOCK; for (int k = 0; k < 3; k++) ear[k] = F(a[1 + k]); return 0; }
AIL(set_listener_3D_orientation, 7) { LOCK; for (int k = 0; k < 3; k++) face_[k] = F(a[1 + k]), up_[k] = F(a[4 + k]); return 0; }
AIL(set_3D_distance_factor, 2) { distf = F(a[1]); return 0; }
AIL(set_3D_doppler_factor, 2) { return 0; }
AIL(set_3D_rolloff_factor, 2) { roll = F(a[1]); return 0; }
AIL(set_digital_master_reverb, 4) { return 0; }
AIL(set_digital_master_reverb_levels, 3) { return 0; }
AIL(set_room_type, 2) { return 0; }
AIL(register_EOS_callback, 2) { VV; u32 o = v->cb; v->cb = a[1]; return o; }
AIL(open_stream, 3) {
    char t[1024], h[1200]; host_path(utf8_a(S(a[1]), t, sizeof t), h, sizeof h); NSData *d = [NSData dataWithContentsOfFile:@(h) options:NSDataReadingMappedIfSafe error:nil]; if (!d) { logf_("[sound] no file %s", h); return 0; }
    auto p = decode(d, h, true); if (!p) return 0; if (env("CIV_FILES")) logf_("[sound] stream %s", h); Voice *v = voice_new(); LOCK; v->stream = true; v->pcm = p; v->rate = p->rate; return v->h;
}
AIL(close_stream, 1) { VV; LOCK; v->state = DONE; if (v->pcm) v->pcm->stop = true; v->pcm = nullptr; v->used = false; return 0; }
AIL(start_stream, 1) { VV; LOCK; v->pos = 0; v->left = v->loops; v->ramp = false; v->ended = 0; v->state = PLAYING; return 0; }
AIL(pause_stream, 2) { VV; LOCK; if (a[1]) { if (v->state == PLAYING) v->state = STOPPED; } else if (v->state == STOPPED || (v->state == DONE && a[1] == 0 && v->pos == 0)) v->state = PLAYING; return 0; }
AIL(service_stream, 2) { return 1; }
AIL(stream_status, 1) { VV; return v->state; }
AIL(set_stream_loop_count, 2) { VV; v->loops = v->left = a[1]; return 0; }
AIL(stream_loop_count, 1) { VV; return v->left; }
AIL(set_stream_ms_position, 2) { VV; LOCK; if (v->pcm) v->pos = a[1] / 1000.0 * v->pcm->rate; return 0; }
AIL(stream_ms_position, 3) { VV; ms(v, a[1], a[2]); return 0; }
AIL(stream_sample_handle, 1) { return a[0]; }
AIL(register_stream_callback, 2) { VV; u32 o = v->scb; v->scb = a[1]; return o; }

// ---------------------------------------------------------------- DirectSound, for Bink
static u32 vt_ds, vt_buf;
#define M_(N) static u32 N(Ctx *c, u32 *a)
static u32 buf_new() { u32 o = galloc(16); w32(o, vt_buf); w32(o + 4, 1); Voice *v = voice_new(); v->ds = o; v->pcm = std::make_shared<Pcm>(); w32(o + 8, v->h); return o; }
#define BV Voice *v = V(r32(a[0] + 8)); if (!v) return 0x88780032
M_(u_QI) { w32(a[2], a[0]); w32(a[0] + 4, r32(a[0] + 4) + 1); return 0; }
M_(u_AddRef) { u32 n = r32(a[0] + 4) + 1; w32(a[0] + 4, n); return n; }
M_(s_Release_) { u32 n = r32(a[0] + 4); if (n > 1) w32(a[0] + 4, --n); return n; }
M_(s_Create) {
    u32 d = a[1], f = r32(d + 16); u32 o = buf_new(); Voice *v = V(r32(o + 8)); LOCK; v->size = r32(d + 8); if (!v->size) v->size = 4096; v->mem = galloc(v->size); if (f) { v->pcm->ch = r16(f + 2); v->rate = r32(f + 4); v->bits = r16(f + 14); } v->pcm->rate = v->rate; w32(a[2], o); return 0;
}
M_(zero2) { return 0; }
M_(s_Caps) { u32 p = a[1]; u32 n = r32(p); memset(P(p + 4), 0, n - 4); w32(p + 4, 0xf5f); return 0; }
M_(s_Speaker) { w32(a[1], 4); return 0; }
M_(b_Release) { u32 n = r32(a[0] + 4) - 1; w32(a[0] + 4, n); if (!n) { Voice *v = V(r32(a[0] + 8)); { LOCK; v->state = DONE; v->used = false; } gfree(v->mem); gfree(a[0]); } return n; }
M_(b_Caps) { BV; w32(a[1] + 4, 0xe0); w32(a[1] + 8, v->size); return 0; }
M_(b_Pos) { BV; int fb = v->pcm->ch * v->bits / 8; u32 p = (u32)v->pos * fb % v->size; if (a[1]) w32(a[1], p); if (a[2]) w32(a[2], v->state == PLAYING ? (p + (u32)(v->rate / 60) * fb) % v->size : p); return 0; }
M_(b_Format) { BV; if (a[1] && a[2] >= 16) { u32 p = a[1]; int fb = v->pcm->ch * v->bits / 8; w16(p, 1); w16(p + 2, v->pcm->ch); w32(p + 4, (u32)v->rate); w32(p + 8, (u32)v->rate * fb); w16(p + 12, fb); w16(p + 14, v->bits); } if (a[3]) w32(a[3], 18); return 0; }
M_(b_GetVol) { BV; w32(a[1], v->vol <= 0 ? -10000 : (i32)(2000 * log10f(v->vol))); return 0; }
M_(b_SetVol) { BV; v->vol = (i32)a[1] <= -10000 ? 0 : powf(10, (i32)a[1] / 2000.f); return 0; }
M_(b_SetPan) { BV; float p = (i32)a[1]; v->pan = p < 0 ? .5f * powf(10, p / 2000) : 1 - .5f * powf(10, -p / 2000); return 0; }
M_(b_GetFreq) { BV; w32(a[1], (u32)v->rate); return 0; }
M_(b_SetFreq) { BV; v->rate = a[1] ? a[1] : v->pcm->rate; return 0; }
M_(b_Status) { BV; w32(a[1], v->state == PLAYING ? v->dsloop ? 5 : 1 : 0); return 0; }
M_(b_Lock_) { BV; u32 at = a[1], n = a[2]; if (a[7] & 2) n = v->size; if (a[7] & 1) { u32 t = galloc(8), q[3] = {a[0], t, t + 4}; b_Pos(c, q); at = r32(t + 4); gfree(t); } if (at >= v->size) return 0x80070057; if (n > v->size) n = v->size; u32 x = std::min(n, v->size - at); w32(a[3], v->mem + at); w32(a[4], x); if (a[5]) w32(a[5], n > x ? v->mem : 0); if (a[6]) w32(a[6], n - x); return 0; }
M_(b_Play) { BV; LOCK; v->dsloop = a[3] & 1; v->ramp = false; v->state = PLAYING; return 0; }
M_(b_SetPos) { BV; LOCK; v->pos = a[1] / (v->pcm->ch * v->bits / 8); return 0; }
M_(b_SetFormat) { BV; LOCK; u32 f = a[1]; v->pcm->ch = r16(f + 2); v->rate = v->pcm->rate = r32(f + 4); v->bits = r16(f + 14); return 0; }
M_(b_Stop) { BV; LOCK; v->state = STOPPED; return 0; }
static u32 ds_get() {
    if (dsobj) { w32(dsobj + 4, r32(dsobj + 4) + 1); return dsobj; }
    struct E { const char *n; int k; HostFn f; }; E s[] = {{"DS.QI", 3, u_QI}, {"DS.AddRef", 1, u_AddRef}, {"DS.Release", 1, s_Release_}, {"DS.CreateSoundBuffer", 4, s_Create}, {"DS.GetCaps", 2, s_Caps}, {"DS.Duplicate", 3, zero2}, {"DS.SetCooperativeLevel", 3, zero2}, {"DS.Compact", 1, zero2}, {"DS.GetSpeakerConfig", 2, s_Speaker}, {"DS.SetSpeakerConfig", 2, zero2}, {"DS.Initialize", 2, zero2}};
    E b[] = {{"DSB.QI", 3, u_QI}, {"DSB.AddRef", 1, u_AddRef}, {"DSB.Release", 1, b_Release}, {"DSB.GetCaps", 2, b_Caps}, {"DSB.GetCurrentPosition", 3, b_Pos}, {"DSB.GetFormat", 4, b_Format}, {"DSB.GetVolume", 2, b_GetVol}, {"DSB.GetPan", 2, zero2}, {"DSB.GetFrequency", 2, b_GetFreq}, {"DSB.GetStatus", 2, b_Status}, {"DSB.Initialize", 3, zero2}, {"DSB.Lock", 8, b_Lock_}, {"DSB.Play", 4, b_Play}, {"DSB.SetCurrentPosition", 2, b_SetPos}, {"DSB.SetFormat", 2, b_SetFormat}, {"DSB.SetVolume", 2, b_SetVol}, {"DSB.SetPan", 2, b_SetPan}, {"DSB.SetFrequency", 2, b_SetFreq}, {"DSB.Stop", 1, b_Stop}, {"DSB.Unlock", 5, zero2}, {"DSB.Restore", 1, zero2}};
    vt_ds = galloc(sizeof s / sizeof *s * 4); int k = 0; for (auto &e : s) w32(vt_ds + 4 * k++, thunk(e.n, e.k, e.f)); vt_buf = galloc(sizeof b / sizeof *b * 4); k = 0; for (auto &e : b) w32(vt_buf + 4 * k++, thunk(e.n, e.k, e.f)); dsobj = galloc(16); w32(dsobj, vt_ds); w32(dsobj + 4, 1); return dsobj;
}
AIL(get_DirectSound_info, 3) { if (a[1]) w32(a[1], ds_get()); if (a[2]) w32(a[2], 0); return 0; }
#define DSO(NUM, N) static u32 ds_##NUM(Ctx *c, u32 *a); __attribute__((constructor)) static void reg_ds_##NUM() { static Api x = {"dsound", "#" #NUM, N, ds_##NUM}; api_add(&x); } static u32 ds_##NUM(Ctx *c, u32 *a)
DSO(1, 3) { w32(a[1], ds_get()); return 0; }
static u32 out_guid() { static u32 g; if (!g) { g = galloc(16); w32(g, 0x4c1a0b52); w32(g + 4, 0x11db4a7e); w32(g + 8, 0x0a00d28e); w32(g + 12, 0x4e8c7cc9); } return g; }
DSO(2, 2) { u32 m = gstr(""); if (guest_call(a[0], 4, 0, gstr("Primary Sound Driver"), m, a[1])) guest_call(a[0], 4, out_guid(), gstr("Mac sound output"), m, a[1]); return 0; }
// recording: a device that hears nothing (voice chat), so that the program neither complains nor needs the microphone
static u32 cap_pos(u32 o) { u32 rate = r32(o + 16), sz = r32(o + 12); return r32(o + 20) ? (u32)((now_ns() - r64(o + 24)) / 1000000ull * rate / 1000) / 4 * 4 % sz : 0; }
M_(cb_Release) { u32 n = r32(a[0] + 4) - 1; w32(a[0] + 4, n); if (!n) { gfree(r32(a[0] + 8)); gfree(a[0]); } return n; }
M_(cb_Caps) { w32(a[1] + 4, 0); w32(a[1] + 8, r32(a[0] + 12)); return 0; }
M_(cb_Pos) { u32 p = cap_pos(a[0]); if (a[1]) w32(a[1], p); if (a[2]) w32(a[2], p); return 0; }
M_(cb_Status) { w32(a[1], r32(a[0] + 20) ? 3 : 0); return 0; }
M_(cb_Lock) { u32 z = r32(a[0] + 12), m = r32(a[0] + 8), at = a[1], n = a[7] & 1 ? z : a[2]; if (at >= z || n > z) return 0x80070057; u32 x = std::min(n, z - at); w32(a[3], m + at); w32(a[4], x); if (a[5]) w32(a[5], n > x ? m : 0); if (a[6]) w32(a[6], n - x); return 0; }
M_(cb_Start) { w32(a[0] + 20, 1); w64(a[0] + 24, now_ns()); return 0; }
M_(cb_Stop) { w32(a[0] + 20, 0); return 0; }
M_(cd_Caps) { w32(a[1] + 4, 0); w32(a[1] + 8, 0xfff); w32(a[1] + 12, 2); return 0; }
static u32 vt_cb;
M_(cd_Create) { u32 d = a[1], f = r32(d + 16), o = galloc(32), z = r32(d + 8); memset(P(o), 0, 32); w32(o, vt_cb); w32(o + 4, 1); w32(o + 8, galloc(z)); memset(P(r32(o + 8)), 0, z); w32(o + 12, z); w32(o + 16, f ? r32(f + 8) : 16000); w32(a[2], o); return 0; }
DSO(6, 3) {
    static u32 g; struct E { const char *n; int k; HostFn f; }; if (!g) {
        E d[] = {{"DSC.QI", 3, u_QI}, {"DSC.AddRef", 1, u_AddRef}, {"DSC.Release", 1, s_Release_}, {"DSC.CreateCaptureBuffer", 4, cd_Create}, {"DSC.GetCaps", 2, cd_Caps}, {"DSC.Initialize", 2, zero2}};
        E b[] = {{"DCB.QI", 3, u_QI}, {"DCB.AddRef", 1, u_AddRef}, {"DCB.Release", 1, cb_Release}, {"DCB.GetCaps", 2, cb_Caps}, {"DCB.GetCurrentPosition", 3, cb_Pos}, {"DCB.GetFormat", 4, zero2}, {"DCB.GetStatus", 2, cb_Status}, {"DCB.Initialize", 3, zero2}, {"DCB.Lock", 8, cb_Lock}, {"DCB.Start", 2, cb_Start}, {"DCB.Stop", 1, cb_Stop}, {"DCB.Unlock", 5, zero2}};
        u32 t = galloc(sizeof d / sizeof *d * 4); int k = 0; for (auto &e : d) w32(t + 4 * k++, thunk(e.n, e.k, e.f)); vt_cb = galloc(sizeof b / sizeof *b * 4); k = 0; for (auto &e : b) w32(vt_cb + 4 * k++, thunk(e.n, e.k, e.f)); g = galloc(16); w32(g, t); w32(g + 4, 1); }
    w32(g + 4, r32(g + 4) + 1); w32(a[1], g); return 0;
}
DSO(7, 2) { u32 m = gstr(""); if (guest_call(a[0], 4, 0, gstr("Primary Sound Capture Driver"), m, a[1])) guest_call(a[0], 4, out_guid(), gstr("Silent input"), m, a[1]); return 0; }
DSO(9, 2) { memcpy(P(a[1]), P(out_guid()), 16); return 0; }
#define WAVE(N, K) API(winmm, N, K) { return 2; }
WAVE(waveOutOpen, 6) WAVE(waveOutClose, 1) WAVE(waveOutPause, 1) WAVE(waveOutPrepareHeader, 3) WAVE(waveOutReset, 1) WAVE(waveOutRestart, 1) WAVE(waveOutSetVolume, 2) WAVE(waveOutUnprepareHeader, 3) WAVE(waveOutWrite, 3)
