/* Windows audio out (waveOut, 16-bit stereo) plus an optional WAV recorder. */
#define COBJMACROS
#include "audio.h"
#include "../core/log.h"
#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <stdio.h>
#include <string.h>

#define NBUF 8
#define BUF_FRAMES 800          /* one 60 Hz frame at 44.1 kHz is 735; rate control varies it a little */

static HWAVEOUT g_wo;
static WAVEHDR g_hdr[NBUF];
static int16_t g_buf[NBUF][BUF_FRAMES * 2];
static int g_next, g_rate;

static char g_device[160];                 /* the wanted device's name, "" = Windows' default */
static int g_paused;

/* ---- the PC's devices ----
 * A device's whole name as Windows' sound settings show it ("Speakers (Realtek(R) Audio)"): waveOut's own names
 * stop at 31 letters, so the device's endpoint (Core Audio) is asked for its friendly name, else waveOut's. */
#ifndef DRV_QUERYFUNCTIONINSTANCEID
#define DRV_QUERYFUNCTIONINSTANCEID (DRV_RESERVED + 17)
#define DRV_QUERYFUNCTIONINSTANCEIDSIZE (DRV_RESERVED + 18)
#endif
#define MAX_DEVS 32
static char g_dev_names[MAX_DEVS][160];
static int g_ndevs, g_listed;
static const CLSID k_CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const IID k_IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const PROPERTYKEY k_PKEY_Device_FriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

static int friendly_name(IMMDeviceEnumerator *en, UINT i, char *out, int out_size) {
    if (!en) return 0;
    ULONG size = 0;
    if (waveOutMessage((HWAVEOUT)(UINT_PTR)i, DRV_QUERYFUNCTIONINSTANCEIDSIZE, (DWORD_PTR)&size, 0) != MMSYSERR_NOERROR || !size ||
        size > 4096) return 0;
    wchar_t id[2100];
    memset(id, 0, sizeof id);
    if (waveOutMessage((HWAVEOUT)(UINT_PTR)i, DRV_QUERYFUNCTIONINSTANCEID, (DWORD_PTR)id, size) != MMSYSERR_NOERROR) return 0;
    int ok = 0;
    IMMDevice *d = NULL;
    IPropertyStore *ps = NULL;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDevice(en, id, &d)) && SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &k_PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            ok = WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, out, out_size, NULL, NULL) > 0;
        PropVariantClear(&v);
    }
    if (ps) IPropertyStore_Release(ps);
    if (d) IMMDevice_Release(d);
    return ok;
}
static void list_devices(void) {
    g_ndevs = 0;
    g_listed = 1;
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *en = NULL;
    if (FAILED(CoCreateInstance(&k_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &k_IID_IMMDeviceEnumerator, (void **)&en))) en = NULL;
    UINT n = waveOutGetNumDevs();
    for (UINT i = 0; i < n && i < MAX_DEVS; i++) {
        char *name = g_dev_names[g_ndevs];
        name[0] = 0;
        if (!friendly_name(en, i, name, 160)) {
            WAVEOUTCAPSW caps;
            memset(&caps, 0, sizeof caps);
            if (waveOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR)
                WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, name, 160, NULL, NULL);
        }
        if (!name[0]) snprintf(name, 160, "Sound device %u", i + 1);
        g_ndevs++;
    }
    if (en) IMMDeviceEnumerator_Release(en);
    if (SUCCEEDED(co)) CoUninitialize();
}
int audio_device_count(void) { if (!g_listed) list_devices(); return g_ndevs; }
const char *audio_device_name(int i) { if (!g_listed) list_devices(); return i >= 0 && i < g_ndevs ? g_dev_names[i] : ""; }

/* Open the sound card: the wanted device if it is there, else Windows' default. */
static int open_device(void) {
    WAVEFORMATEX f = {0};
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = 2;
    f.nSamplesPerSec = (DWORD)g_rate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = 4;
    f.nAvgBytesPerSec = (DWORD)g_rate * 4;
    UINT id = WAVE_MAPPER;
    if (g_device[0]) {
        list_devices();
        for (int i = 0; i < g_ndevs; i++) if (!strcmp(g_dev_names[i], g_device)) { id = (UINT)i; break; }
    }
    if (waveOutOpen(&g_wo, id, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR &&
        (id == WAVE_MAPPER || waveOutOpen(&g_wo, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)) {
        g_wo = NULL;
        return 0;
    }
    for (int i = 0; i < NBUF; i++) {
        memset(&g_hdr[i], 0, sizeof g_hdr[i]);
        g_hdr[i].lpData = (LPSTR)g_buf[i];
        g_hdr[i].dwBufferLength = BUF_FRAMES * 4;
        g_hdr[i].dwFlags = WHDR_DONE;
    }
    g_next = 0;
    if (g_paused) waveOutPause(g_wo);
    rt_log("audio: sound output %s", id == WAVE_MAPPER ? "Windows default" : g_device);
    return 1;
}
static void close_device(void) {
    if (!g_wo) return;
    waveOutReset(g_wo);                    /* every buffer comes back marked done */
    for (int i = 0; i < NBUF; i++) if (g_hdr[i].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(g_wo, &g_hdr[i], sizeof g_hdr[i]);
    waveOutClose(g_wo);
    g_wo = NULL;
}

static int g_opened;
int audio_init(int rate) {
    g_rate = rate;
    g_opened = 1;
    return open_device();
}

void audio_set_device(const char *name) {
    if (!name) name = "";
    if (!strcmp(name, g_device)) return;
    snprintf(g_device, sizeof g_device, "%s", name);
    if (!g_opened) return;               /* (before start-up: audio_init opens it) */
    close_device();
    open_device();
}

void audio_pause(int on) {
    if (on == g_paused) return;
    g_paused = on;
    if (g_wo) { if (on) waveOutPause(g_wo); else waveOutRestart(g_wo); }
}

/* Queue one frame's worth of samples (up to BUF_FRAMES). If every buffer is still playing, it is dropped. */
void audio_push(const int16_t *stereo, int frames) {
    if (!g_wo) return;
    WAVEHDR *h = &g_hdr[g_next];
    if (!(h->dwFlags & WHDR_DONE)) return;
    if (h->dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(g_wo, h, sizeof *h);
    if (frames > BUF_FRAMES) frames = BUF_FRAMES;
    memcpy(g_buf[g_next], stereo, (size_t)frames * 4);
    h->dwBufferLength = (DWORD)frames * 4;
    h->dwFlags = 0;
    waveOutPrepareHeader(g_wo, h, sizeof *h);
    waveOutWrite(g_wo, h, sizeof *h);
    g_next = (g_next + 1) % NBUF;
}

/* number of buffers queued and not yet played (-1 when audio is off) */
int audio_queued(void) {
    if (!g_wo) return -1;
    int n = 0;
    for (int i = 0; i < NBUF; i++) if (!(g_hdr[i].dwFlags & WHDR_DONE)) n++;
    return n;
}

/* ---------------------------------------------------------------- WAV recorder */
static FILE *g_wav;
static uint32_t g_wav_bytes;

int wav_open(const char *path, int rate) {
    g_wav = fopen(path, "wb");
    if (!g_wav) return 0;
    uint8_t hdr[44] = {0};
    fwrite(hdr, 1, 44, g_wav);           /* patched in wav_close */
    g_wav_bytes = 0;
    g_rate = rate;
    return 1;
}

void wav_write(const int16_t *stereo, int frames) {
    if (!g_wav) return;
    fwrite(stereo, 4, (size_t)frames, g_wav);
    g_wav_bytes += (uint32_t)frames * 4;
}

void wav_close(void) {
    if (!g_wav) return;
    uint32_t riff = 36 + g_wav_bytes, fmt = 16, rate = (uint32_t)g_rate, bps = rate * 4;
    uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    fseek(g_wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, g_wav); fwrite(&riff, 4, 1, g_wav); fwrite("WAVEfmt ", 1, 8, g_wav);
    fwrite(&fmt, 4, 1, g_wav); fwrite(&pcm, 2, 1, g_wav); fwrite(&ch, 2, 1, g_wav);
    fwrite(&rate, 4, 1, g_wav); fwrite(&bps, 4, 1, g_wav); fwrite(&align, 2, 1, g_wav); fwrite(&bits, 2, 1, g_wav);
    fwrite("data", 1, 4, g_wav); fwrite(&g_wav_bytes, 4, 1, g_wav);
    fclose(g_wav);
    g_wav = NULL;
}
