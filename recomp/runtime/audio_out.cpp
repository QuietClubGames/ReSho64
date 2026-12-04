// Audio output via the Windows waveOut API (part of Windows, no extra libraries), plus an
// optional WAV recording for checking the sound without speakers.
//
// The emulator produces audio in step with emulated time (one frame's worth per vblank), and
// the window is paced to the real frame rate, so playback just queues buffers. If the queue
// gets too far ahead (e.g. running unthrottled) old audio is dropped rather than lagging.
#include "audio_out.h"
#include "frontend/frontend.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#endif

namespace {

FILE* g_wav = nullptr;
uint32_t g_wav_frames = 0;
int g_rate = 44100;

#ifdef _WIN32
HWAVEOUT g_wo = nullptr;
bool g_play, g_paused;
std::string g_device;                      // the wanted device's name, "" = Windows' default
std::vector<std::string> g_dev_names;      // the PC's devices, as last listed
struct Buf { WAVEHDR hdr; std::vector<int16_t> data; };
std::deque<Buf*> g_queued;
std::vector<int16_t> g_pending;
constexpr int CHUNK_FRAMES = 735;          // ~1/60 s per buffer
constexpr size_t MAX_QUEUED = 8;           // ~130 ms of latency at most

void reclaim() {
    while (!g_queued.empty() && (g_queued.front()->hdr.dwFlags & WHDR_DONE)) {
        Buf* b = g_queued.front();
        g_queued.pop_front();
        waveOutUnprepareHeader(g_wo, &b->hdr, sizeof(WAVEHDR));
        delete b;
    }
}

void submit(const int16_t* s, int frames) {
    reclaim();
    if (g_queued.size() >= MAX_QUEUED) return;   // running ahead of real time: drop
    Buf* b = new Buf;
    b->data.assign(s, s + frames * 2);
    // volume from the menu (perceptual curve); playback only, so WAV recordings stay exact
    const int vol = fe_volume();
    if (vol < 100) {
        const int v = vol * vol / 100;
        for (auto& x : b->data) x = (int16_t)(x * v / 100);
    }
    memset(&b->hdr, 0, sizeof(b->hdr));
    b->hdr.lpData = (LPSTR)b->data.data();
    b->hdr.dwBufferLength = (DWORD)(b->data.size() * sizeof(int16_t));
    waveOutPrepareHeader(g_wo, &b->hdr, sizeof(WAVEHDR));
    waveOutWrite(g_wo, &b->hdr, sizeof(WAVEHDR));
    g_queued.push_back(b);
}
#endif

#ifdef _WIN32
// A device's whole name as Windows' sound settings show it ("Speakers (Realtek(R) Audio)"): waveOut's own names
// stop at 31 letters, so ask the device's endpoint (Core Audio) for its friendly name, falling back to waveOut's.
#ifndef DRV_QUERYFUNCTIONINSTANCEID
#define DRV_QUERYFUNCTIONINSTANCEID (DRV_RESERVED + 17)
#define DRV_QUERYFUNCTIONINSTANCEIDSIZE (DRV_RESERVED + 18)
#endif
const CLSID k_CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const IID k_IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
const PROPERTYKEY k_PKEY_Device_FriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

bool friendly_name(IMMDeviceEnumerator* en, UINT i, char* out, int out_size) {
    if (!en) return false;
    ULONG size = 0;
    if (waveOutMessage((HWAVEOUT)(UINT_PTR)i, DRV_QUERYFUNCTIONINSTANCEIDSIZE, (DWORD_PTR)&size, 0) != MMSYSERR_NOERROR || !size)
        return false;
    std::vector<wchar_t> id(size / sizeof(wchar_t) + 1);
    if (waveOutMessage((HWAVEOUT)(UINT_PTR)i, DRV_QUERYFUNCTIONINSTANCEID, (DWORD_PTR)id.data(), size) != MMSYSERR_NOERROR)
        return false;
    bool ok = false;
    IMMDevice* d = nullptr;
    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(en->GetDevice(id.data(), &d)) && SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(k_PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            ok = WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, out, out_size, nullptr, nullptr) > 0;
        PropVariantClear(&v);
    }
    if (ps) ps->Release();
    if (d) d->Release();
    return ok;
}

void list_devices() {
    g_dev_names.clear();
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(k_CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, k_IID_IMMDeviceEnumerator, (void**)&en))) en = nullptr;
    const UINT n = waveOutGetNumDevs();
    for (UINT i = 0; i < n && i < 32; i++) {
        char name[160] = "";
        if (!friendly_name(en, i, name, sizeof name)) {
            WAVEOUTCAPSW caps = {};
            if (waveOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR)
                WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, name, sizeof name, nullptr, nullptr);
        }
        g_dev_names.push_back(name);
    }
    if (en) en->Release();
    if (SUCCEEDED(co)) CoUninitialize();
}

// Open the sound card: the wanted device if it is there, else Windows' default.
void open_device() {
    WAVEFORMATEX fmt = {};
    fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.nSamplesPerSec = (DWORD)g_rate;
    fmt.wBitsPerSample = 16; fmt.nBlockAlign = 4; fmt.nAvgBytesPerSec = (DWORD)g_rate * 4;
    UINT id = WAVE_MAPPER;
    if (!g_device.empty()) {
        list_devices();
        for (size_t i = 0; i < g_dev_names.size(); i++)
            if (g_dev_names[i] == g_device) { id = (UINT)i; break; }
    }
    if (waveOutOpen(&g_wo, id, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR &&
        (id == WAVE_MAPPER || waveOutOpen(&g_wo, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)) {
        g_wo = nullptr;
        fprintf(stderr, "[audio] no audio device; continuing silently\n");
        return;
    }
    if (g_paused) waveOutPause(g_wo);
    fprintf(stderr, "[audio] sound output: %s\n", id == WAVE_MAPPER ? "Windows default" : g_device.c_str());
}

void close_device() {
    if (!g_wo) return;
    waveOutReset(g_wo);                    // every buffer comes back marked done
    reclaim();
    waveOutClose(g_wo);
    g_wo = nullptr;
}
#endif

void wav_header(FILE* f, uint32_t frames) {
    auto u32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
    fwrite("RIFF", 1, 4, f); u32(36 + frames * 4); fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(1); u16(2); u32((uint32_t)g_rate); u32((uint32_t)g_rate * 4); u16(4); u16(16);
    fwrite("data", 1, 4, f); u32(frames * 4);
}

} // namespace

void audio_out_init(int sample_rate, bool play, const char* wav_path) {
    g_rate = sample_rate;
    if (wav_path) {
        g_wav = fopen(wav_path, "wb");
        if (g_wav) wav_header(g_wav, 0);
        else fprintf(stderr, "[audio] can't write %s\n", wav_path);
    }
#ifdef _WIN32
    g_play = play;
    if (play) open_device();
#endif
}

void audio_out_push(const int16_t* s, int frames) {
    if (g_wav) { fwrite(s, 4, (size_t)frames, g_wav); g_wav_frames += (uint32_t)frames; }
#ifdef _WIN32
    if (!g_wo) return;
    g_pending.insert(g_pending.end(), s, s + frames * 2);
    while (g_pending.size() >= (size_t)CHUNK_FRAMES * 2) {
        submit(g_pending.data(), CHUNK_FRAMES);
        g_pending.erase(g_pending.begin(), g_pending.begin() + CHUNK_FRAMES * 2);
    }
#endif
}

// The pause menu stops the sound card instead of letting it run dry (and resumes where it stopped).
void audio_out_pause(bool on) {
#ifdef _WIN32
    g_paused = on;
    if (!g_wo) return;
    if (on) waveOutPause(g_wo);
    else waveOutRestart(g_wo);
#else
    (void)on;
#endif
}

int audio_out_device_count(void) {
#ifdef _WIN32
    static DWORD last;
    if (g_dev_names.empty() || GetTickCount() - last > 2000) { list_devices(); last = GetTickCount(); }   // (asked every frame the row shows)
    return (int)g_dev_names.size();
#else
    return 0;
#endif
}

const char* audio_out_device_name(int i) {
#ifdef _WIN32
    return i >= 0 && i < (int)g_dev_names.size() ? g_dev_names[(size_t)i].c_str() : "";
#else
    (void)i;
    return "";
#endif
}

void audio_out_set_device(const char* name) {
#ifdef _WIN32
    const std::string want = name ? name : "";
    if (want == g_device) return;
    g_device = want;
    if (!g_play) return;                   // (not open yet: audio_out_init opens the wanted one)
    close_device();
    g_pending.clear();
    open_device();
#else
    (void)name;
#endif
}

void audio_out_close(void) {
    if (g_wav) {
        fseek(g_wav, 0, SEEK_SET);
        wav_header(g_wav, g_wav_frames);
        fclose(g_wav);
        g_wav = nullptr;
    }
}
