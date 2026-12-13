#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <dirent.h>
#include <sys/stat.h>
#include <kernel.h>
#include <sifrpc.h>
#include <iopcontrol.h>
#include <libcdvd.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <libpad.h>
#include <audsrv.h>
#include <gsKit.h>
#include <dmaKit.h>

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#include "stb_image.h"

extern unsigned char iomanX_irx[];
extern unsigned int size_iomanX_irx;
extern unsigned char fileXio_irx[];
extern unsigned int size_fileXio_irx;
extern unsigned char bdm_irx[];
extern unsigned int size_bdm_irx;
extern unsigned char bdmfs_fatfs_irx[];
extern unsigned int size_bdmfs_fatfs_irx;
extern unsigned char usbd_irx[];
extern unsigned int size_usbd_irx;
extern unsigned char usbmass_bd_irx[];
extern unsigned int size_usbmass_bd_irx;
extern unsigned char audsrv_irx[];
extern unsigned int size_audsrv_irx;
extern unsigned char cdfs_irx[];
extern unsigned int size_cdfs_irx;

#define MAX_FILES         128
#define VISIBLE_FILES     11
#define MAX_LYRIC_LINES   300
#define MP3_BUF_SIZE      (32 * 1024)
#define SPECTRUM_BANDS    20
#define COVER_DIM         128

typedef struct {
    char name[128];
    int isDir;
    int isMp3;
} FileItem;

typedef struct {
    int timeMs;
    char text[128];
} LyricLine;

typedef struct {
    const char *label;
    s16 mode;
    s16 interlace;
    s16 field;
    int width;
    int height;
    u32 psm;
} VideoPreset;

static const VideoPreset VIDEO_PRESETS[] = {
    { "NTSC 480i (640x448)",  GS_MODE_NTSC,     GS_INTERLACED,    GS_FIELD, 640,  448, GS_PSM_CT32  },
    { "DTV 480p (640x448)",   GS_MODE_DTV_480P, GS_NONINTERLACED, GS_FRAME, 640,  448, GS_PSM_CT32  },
    { "PAL 576i (640x512)",   GS_MODE_PAL,      GS_INTERLACED,    GS_FIELD, 640,  512, GS_PSM_CT32  },
    { "HD Wide (960x540)",    GS_MODE_DTV_480P, GS_NONINTERLACED, GS_FRAME, 960,  540, GS_PSM_CT16S },
    { "DTV 720p (1280x720)",  GS_MODE_DTV_720P, GS_NONINTERLACED, GS_FRAME, 1280, 720, GS_PSM_CT16S }
};
#define NUM_VIDEO_PRESETS 5

static const char *THEME_NAMES[] = { "Verde Streaming", "Ciano Neon", "Roxo Cyber", "Dourado" };
#define NUM_THEMES 4

static const int VOL_LEVELS[] = { 100, 80, 60, 40, 20 };
#define NUM_VOL_LEVELS 5

static int videoPresetIdx = 0;
static int themeIdx = 0;
static int volIdx = 0;
static int settingsOpen = 0;
static int settingsCursor = 0;

static float uiScaleX = 1.0f;
static float uiScaleY = 1.0f;

static inline float sx(float x) { return x * uiScaleX; }
static inline float sy(float y) { return y * uiScaleY; }

static char padBuf[256] __attribute__((aligned(64)));
static u32 coverBuffer[COVER_DIM * COVER_DIM] __attribute__((aligned(64)));
static u8 coverRawRgba[COVER_DIM * COVER_DIM * 4];
static int hasStoredCover = 0;

static const char *DEVICES[] = { "mass:/", "cdfs:/", "mc0:/" };
static const char *DEVICE_LABELS[] = { "USB", "DISCO", "MC" };
#define NUM_DEVICES 3
static int deviceIdx = 0;
static char currentDir[512] = "mass:/";
static FileItem fileList[MAX_FILES];
static int fileCount = 0;
static int cursorIdx = 0;
static int listScroll = 0;

static char trackTitle[128] = "Selecione uma faixa";
static char trackArtist[128] = "Pressione X na lista ao lado";
static char playingFilePath[512] = "";
static int playingFileIndex = -1;
static int hasCoverArt = 0;
static int audioReady = 0;

static GSTEXTURE coverTex;
static u32 coverVramAddr = 0;
static GSFONTM *gsFontM = NULL;

static LyricLine lyrics[MAX_LYRIC_LINES];
static int lyricCount = 0;

static FILE *mp3File = NULL;
static long mp3FileSize = 0;
static long mp3AudioStart = 0;
static mp3dec_t mp3d;
static unsigned char mp3InBuf[MP3_BUF_SIZE];
static mp3d_sample_t pcmOut[MINIMP3_MAX_SAMPLES_PER_FRAME];
static int mp3BytesInBuf = 0;
static int mp3FmtConfigured = 0;
static int isPlaying = 0;
static int isPaused = 0;
static u64 totalBytesPlayed = 0;
static int audioSampleRate = 44100;
static int audioChannels = 2;

static u8 pcmRing[32768];
static int pcmRingRead = 0;
static int pcmRingWrite = 0;
static int pcmRingCount = 0;

static float rawSpectrum[SPECTRUM_BANDS];
static float smoothSpectrum[SPECTRUM_BANDS];
static float peakSpectrum[SPECTRUM_BANDS];

static const float BAND_FREQS[SPECTRUM_BANDS] = {
    55.0f, 85.0f, 120.0f, 170.0f, 240.0f, 330.0f, 450.0f, 620.0f, 850.0f, 1150.0f,
    1550.0f, 2100.0f, 2800.0f, 3700.0f, 4900.0f, 6400.0f, 8300.0f, 10600.0f, 13000.0f, 15500.0f
};

static void initIopAndDrivers(void) {
    SifInitRpc(0);
    while (!SifIopReset("", 0)) {};
    while (!SifIopSync()) {};
    SifInitRpc(0);

    sbv_patch_enable_lmb();
    sbv_patch_disable_prefix_check();

    SifLoadModule("rom0:SIO2MAN", 0, NULL);
    SifLoadModule("rom0:PADMAN", 0, NULL);
    SifLoadModule("rom0:LIBSD", 0, NULL);

    sceCdInit(SCECdINIT);
    sceCdDiskReady(0);

    int ret = 0;
    SifExecModuleBuffer(iomanX_irx, size_iomanX_irx, 0, NULL, &ret);
    SifExecModuleBuffer(fileXio_irx, size_fileXio_irx, 0, NULL, &ret);
    SifExecModuleBuffer(bdm_irx, size_bdm_irx, 0, NULL, &ret);
    SifExecModuleBuffer(bdmfs_fatfs_irx, size_bdmfs_fatfs_irx, 0, NULL, &ret);
    SifExecModuleBuffer(usbd_irx, size_usbd_irx, 0, NULL, &ret);
    SifExecModuleBuffer(usbmass_bd_irx, size_usbmass_bd_irx, 0, NULL, &ret);
    SifExecModuleBuffer(cdfs_irx, size_cdfs_irx, 0, NULL, &ret);

    int audId = SifExecModuleBuffer(audsrv_irx, size_audsrv_irx, 0, NULL, &ret);
    if (audId >= 0 && ret >= 0) {
        if (audsrv_init() == 0) {
            audioReady = 1;
        }
    }
}

static void syncCoverTextureToVram(GSGLOBAL *gsGlobal) {
    if (!hasStoredCover) return;
    memset(&coverTex, 0, sizeof(GSTEXTURE));
    coverTex.Width = COVER_DIM;
    coverTex.Height = COVER_DIM;
    coverTex.PSM = GS_PSM_CT32;
    coverTex.Filter = GS_FILTER_LINEAR;
    coverTex.Mem = coverBuffer;
    coverTex.Vram = coverVramAddr;
    gsKit_texture_upload(gsGlobal, &coverTex);
    hasCoverArt = 1;
}

static void applyVideoPreset(GSGLOBAL *gsGlobal, int presetIdx) {
    if (presetIdx < 0 || presetIdx >= NUM_VIDEO_PRESETS) return;
    const VideoPreset *vp = &VIDEO_PRESETS[presetIdx];

    gsGlobal->Mode = vp->mode;
    gsGlobal->Interlace = vp->interlace;
    gsGlobal->Field = vp->field;
    int bufW = (vp->width > 1280) ? 1280 : vp->width;
    int bufH = (vp->height > 720) ? 720 : vp->height;
    gsGlobal->Width = bufW;
    gsGlobal->Height = bufH;
    gsGlobal->PSM = vp->psm;
    gsGlobal->PSMZ = GS_PSMZ_16S;
    gsGlobal->ZBuffering = GS_SETTING_OFF;
    gsGlobal->DoubleBuffering = GS_SETTING_ON;
    gsGlobal->PrimAlphaEnable = GS_SETTING_OFF;

    gsKit_init_screen(gsGlobal);
    gsKit_mode_switch(gsGlobal, GS_ONESHOT);

    uiScaleX = (float)vp->width / 640.0f;
    uiScaleY = (float)vp->height / 448.0f;

    if (gsFontM) {
        gsKit_fontm_upload(gsGlobal, gsFontM);
        gsFontM->Spacing = 0.85f;
    }

    coverVramAddr = gsKit_vram_alloc(gsGlobal,
                                     gsKit_texture_size(COVER_DIM, COVER_DIM, GS_PSM_CT32),
                                     GSKIT_ALLOC_USERBUFFER);
    if (hasStoredCover) {
        syncCoverTextureToVram(gsGlobal);
    }
}

static void uploadImageToCoverTex(GSGLOBAL *gsGlobal, const unsigned char *rgba, int srcW, int srcH) {
    if (!rgba || srcW <= 0 || srcH <= 0) return;

    for (int y = 0; y < COVER_DIM; y++) {
        int sy = (y * srcH) / COVER_DIM;
        for (int x = 0; x < COVER_DIM; x++) {
            int sx = (x * srcW) / COVER_DIM;
            const unsigned char *p = rgba + (sy * srcW + sx) * 4;
            u8 r = p[0];
            u8 g = p[1];
            u8 b = p[2];
            u8 a = p[3] >> 1;
            coverBuffer[y * COVER_DIM + x] = (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24);
        }
    }
    (void)coverRawRgba;
    hasStoredCover = 1;
    syncCoverTextureToVram(gsGlobal);
}

static int loadCoverFromMemory(GSGLOBAL *gsGlobal, const unsigned char *data, int len) {
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(data, len, &w, &h, &comp)) return 0;
    if (w <= 0 || h <= 0 || w > 600 || h > 600) return 0;
    unsigned char *pixels = stbi_load_from_memory(data, len, &w, &h, &comp, 4);
    if (!pixels) return 0;
    uploadImageToCoverTex(gsGlobal, pixels, w, h);
    stbi_image_free(pixels);
    return 1;
}

static int loadCoverFromFile(GSGLOBAL *gsGlobal, const char *imgPath) {
    int w = 0, h = 0, comp = 0;
    if (!stbi_info(imgPath, &w, &h, &comp)) return 0;
    if (w <= 0 || h <= 0 || w > 600 || h > 600) return 0;
    unsigned char *pixels = stbi_load(imgPath, &w, &h, &comp, 4);
    if (!pixels) return 0;
    uploadImageToCoverTex(gsGlobal, pixels, w, h);
    stbi_image_free(pixels);
    return 1;
}

static u32 readSyncSafe32(const unsigned char *b) {
    return ((u32)(b[0] & 0x7F) << 21) |
           ((u32)(b[1] & 0x7F) << 14) |
           ((u32)(b[2] & 0x7F) << 7)  |
           ((u32)(b[3] & 0x7F));
}

static u32 readBigEndian32(const unsigned char *b) {
    return ((u32)b[0] << 24) | ((u32)b[1] << 16) | ((u32)b[2] << 8) | (u32)b[3];
}

static void normalizeAccentsToAscii(char *str);

static void decodeId3String(const unsigned char *src, int len, char *dst, size_t dstSize) {
    if (len <= 1 || dstSize == 0) {
        dst[0] = '\0';
        return;
    }
    unsigned char enc = src[0];
    const unsigned char *p = src + 1;
    int rem = len - 1;
    size_t out = 0;

    if (enc == 1 || enc == 2) {
        int i = 0;
        if (rem >= 2 && ((p[0] == 0xFF && p[1] == 0xFE) || (p[0] == 0xFE && p[1] == 0xFF))) {
            i = 2;
        }
        for (; i + 1 < rem && out < dstSize - 1; i += 2) {
            unsigned char ch = (p[i] == 0) ? p[i + 1] : p[i];
            if (ch == 0) break;
            if (ch >= 32 && ch <= 126) dst[out++] = (char)ch;
        }
    } else {
        for (int i = 0; i < rem && out < dstSize - 1; i++) {
            if (p[i] == 0) break;
            if (p[i] >= 32 && p[i] <= 126) dst[out++] = (char)p[i];
        }
    }
    dst[out] = '\0';
    normalizeAccentsToAscii(dst);
}

static u32 parseId3v2Metadata(GSGLOBAL *gsGlobal, const char *mp3Path, const char *fallbackName) {
    snprintf(trackTitle, sizeof(trackTitle), "%s", fallbackName);
    char *ext = strrchr(trackTitle, '.');
    if (ext) *ext = '\0';

    snprintf(trackArtist, sizeof(trackArtist), "Artista Desconhecido");
    hasCoverArt = 0;
    hasStoredCover = 0;

    FILE *f = fopen(mp3Path, "rb");
    if (!f) return 0;

    unsigned char hdr[10];
    if (fread(hdr, 1, 10, f) != 10 || memcmp(hdr, "ID3", 3) != 0) {
        fclose(f);
        return 0;
    }

    int verMajor = hdr[3];
    u32 rawTagSize = readSyncSafe32(hdr + 6);
    u32 audioOffset = 10 + rawTagSize;

    u32 readSize = (rawTagSize > 256 * 1024) ? (256 * 1024) : rawTagSize;
    unsigned char *tagBuf = (unsigned char *)malloc(readSize);
    if (!tagBuf) {
        fclose(f);
        return audioOffset;
    }
    u32 bytesRead = (u32)fread(tagBuf, 1, readSize, f);
    fclose(f);

    u32 pos = 0;
    while (pos + 10 <= bytesRead) {
        if (tagBuf[pos] == 0) break;

        char frameId[5];
        memcpy(frameId, tagBuf + pos, 4);
        frameId[4] = '\0';

        u32 frameSize = (verMajor >= 4) ? readSyncSafe32(tagBuf + pos + 4)
                                        : readBigEndian32(tagBuf + pos + 4);
        pos += 10;
        if (frameSize == 0 || pos + frameSize > bytesRead) break;

        const unsigned char *fdata = tagBuf + pos;

        if (strcmp(frameId, "TIT2") == 0) {
            decodeId3String(fdata, (int)frameSize, trackTitle, sizeof(trackTitle));
        } else if (strcmp(frameId, "TPE1") == 0) {
            decodeId3String(fdata, (int)frameSize, trackArtist, sizeof(trackArtist));
        } else if (strcmp(frameId, "APIC") == 0 && !hasCoverArt && frameSize > 16) {
            unsigned char enc = fdata[0];
            u32 idx = 1;
            while (idx < frameSize && fdata[idx] != 0) idx++;
            idx += 2;

            if (enc == 1 || enc == 2) {
                while (idx + 1 < frameSize && !(fdata[idx] == 0 && fdata[idx + 1] == 0)) idx += 2;
                idx += 2;
            } else {
                while (idx < frameSize && fdata[idx] != 0) idx++;
                idx += 1;
            }

            if (idx < frameSize) {
                loadCoverFromMemory(gsGlobal, fdata + idx, (int)(frameSize - idx));
            }
        }
        pos += frameSize;
    }

    free(tagBuf);
    return audioOffset;
}

static void normalizeAccentsToAscii(char *str) {
    if (!str) return;
    unsigned char *src = (unsigned char *)str;
    char *dst = str;

    while (*src) {
        if (src[0] == 0xC3 && src[1] != 0) {
            unsigned char c2 = src[1];
            char out = '?';
            if ((c2 >= 0x80 && c2 <= 0x85) || (c2 >= 0xA0 && c2 <= 0xA5)) out = 'a';
            else if (c2 == 0x87 || c2 == 0xA7) out = 'c';
            else if ((c2 >= 0x88 && c2 <= 0x8B) || (c2 >= 0xA8 && c2 <= 0xAB)) out = 'e';
            else if ((c2 >= 0x8C && c2 <= 0x8F) || (c2 >= 0xAC && c2 <= 0xAF)) out = 'i';
            else if (c2 == 0x91 || c2 == 0xB1) out = 'n';
            else if ((c2 >= 0x92 && c2 <= 0x96) || (c2 == 0x98) || (c2 >= 0xB2 && c2 <= 0xB6) || (c2 == 0xB8)) out = 'o';
            else if ((c2 >= 0x99 && c2 <= 0x9C) || (c2 >= 0xB9 && c2 <= 0xBC)) out = 'u';
            else if (c2 == 0x9D || c2 == 0xBD || c2 == 0xBF) out = 'y';
            *dst++ = out;
            src += 2;
            continue;
        }
        if (src[0] == 0xC2 && src[1] != 0) {
            src += 2;
            continue;
        }
        unsigned char b = *src++;
        if (b >= 32 && b <= 126) {
            *dst++ = (char)b;
        } else if ((b >= 0xC0 && b <= 0xC5) || (b >= 0xE0 && b <= 0xE5)) {
            *dst++ = 'a';
        } else if (b == 0xC7 || b == 0xE7) {
            *dst++ = 'c';
        } else if ((b >= 0xC8 && b <= 0xCB) || (b >= 0xE8 && b <= 0xEB)) {
            *dst++ = 'e';
        } else if ((b >= 0xCC && b <= 0xCF) || (b >= 0xEC && b <= 0xEF)) {
            *dst++ = 'i';
        } else if (b == 0xD1 || b == 0xF1) {
            *dst++ = 'n';
        } else if ((b >= 0xD2 && b <= 0xD6) || b == 0xD8 || (b >= 0xF2 && b <= 0xF6) || b == 0xF8) {
            *dst++ = 'o';
        } else if ((b >= 0xD9 && b <= 0xDC) || (b >= 0xF9 && b <= 0xFC)) {
            *dst++ = 'u';
        }
    }
    *dst = '\0';
}

static void loadMatchingLrc(const char *mp3Path) {
    lyricCount = 0;
    char lrcPath[512];
    snprintf(lrcPath, sizeof(lrcPath), "%s", mp3Path);

    char *dot = strrchr(lrcPath, '.');
    if (!dot) return;
    strcpy(dot, ".lrc");

    FILE *f = fopen(lrcPath, "r");
    if (!f) {
        strcpy(dot, ".LRC");
        f = fopen(lrcPath, "r");
    }
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f) && lyricCount < MAX_LYRIC_LINES) {
        int min = 0, sec = 0, centi = 0;
        char *bracketEnd = strchr(line, ']');
        if (line[0] == '[' && bracketEnd != NULL) {
            if (sscanf(line + 1, "%d:%d.%d", &min, &sec, &centi) >= 2) {
                lyrics[lyricCount].timeMs = (min * 60 * 1000) + (sec * 1000) + (centi * 10);
                char *txt = bracketEnd + 1;
                while (*txt == ' ') txt++;
                size_t len = strlen(txt);
                while (len > 0 && (txt[len - 1] == '\n' || txt[len - 1] == '\r')) {
                    txt[--len] = '\0';
                }
                snprintf(lyrics[lyricCount].text, sizeof(lyrics[lyricCount].text), "%s", txt);
                normalizeAccentsToAscii(lyrics[lyricCount].text);
                lyricCount++;
            }
        }
    }
    fclose(f);
}

static void updateSpectrumFromPcm(const int16_t *pcm, int samples, int channels, int sampleRate) {
    if (samples < 128 || sampleRate <= 0) return;
    int N = (samples > 256) ? 256 : samples;

    for (int b = 0; b < SPECTRUM_BANDS; b++) {
        float freq = BAND_FREQS[b];
        if (freq >= sampleRate * 0.48f) {
            rawSpectrum[b] = 0.0f;
            continue;
        }
        float omega = (2.0f * 3.14159265f * freq) / (float)sampleRate;
        float coeff = 2.0f * cosf(omega);
        float q0 = 0.0f, q1 = 0.0f, q2 = 0.0f;

        for (int i = 0; i < N; i++) {
            float s = (float)pcm[i * channels] / 32768.0f;
            q0 = coeff * q1 - q2 + s;
            q2 = q1;
            q1 = q0;
        }
        float mag = sqrtf(q1 * q1 + q2 * q2 - q1 * q2 * coeff) / (float)(N / 2);
        float norm = mag * 4.8f;
        if (norm > 1.0f) norm = 1.0f;
        rawSpectrum[b] = norm;
    }
}

static void applyOutputVolume(void) {
    if (!audioReady) return;
    int vol = (MAX_VOLUME * VOL_LEVELS[volIdx]) / 100;
    audsrv_set_volume(vol);
}

static void stopCurrentTrack(void) {
    if (mp3File) {
        fclose(mp3File);
        mp3File = NULL;
    }
    if (audioReady) {
        audsrv_stop_audio();
    }
    isPlaying = 0;
    isPaused = 0;
    mp3BytesInBuf = 0;
    mp3FmtConfigured = 0;
    pcmRingRead = pcmRingWrite = pcmRingCount = 0;
    for (int b = 0; b < SPECTRUM_BANDS; b++) rawSpectrum[b] = 0.0f;
}

static void startTrackFromList(GSGLOBAL *gsGlobal, int index) {
    if (index < 0 || index >= fileCount || !fileList[index].isMp3) return;

    stopCurrentTrack();
    playingFileIndex = index;

    size_t len = strlen(currentDir);
    if (len > 0 && currentDir[len - 1] == '/')
        snprintf(playingFilePath, sizeof(playingFilePath), "%s%s", currentDir, fileList[index].name);
    else
        snprintf(playingFilePath, sizeof(playingFilePath), "%s/%s", currentDir, fileList[index].name);

    u32 audioOffset = parseId3v2Metadata(gsGlobal, playingFilePath, fileList[index].name);

    if (!hasCoverArt) {
        char coverPath[512];
        snprintf(coverPath, sizeof(coverPath), "%scover.jpg", currentDir);
        if (!loadCoverFromFile(gsGlobal, coverPath)) {
            snprintf(coverPath, sizeof(coverPath), "%sCOVER.JPG", currentDir);
            loadCoverFromFile(gsGlobal, coverPath);
        }
    }

    loadMatchingLrc(playingFilePath);

    mp3File = fopen(playingFilePath, "rb");
    if (!mp3File) {
        snprintf(trackArtist, sizeof(trackArtist), "Falha ao abrir arquivo");
        return;
    }
    fseek(mp3File, 0, SEEK_END);
    mp3FileSize = ftell(mp3File);
    mp3AudioStart = (long)audioOffset;
    fseek(mp3File, mp3AudioStart, SEEK_SET);

    mp3dec_init(&mp3d);
    mp3BytesInBuf = 0;
    mp3FmtConfigured = 0;
    totalBytesPlayed = 0;
    isPaused = 0;
    isPlaying = 1;
}

static void playNextMp3(GSGLOBAL *gsGlobal, int direction) {
    if (fileCount == 0) return;
    int start = (playingFileIndex >= 0) ? playingFileIndex : cursorIdx;
    for (int step = 1; step <= fileCount; step++) {
        int idx = (start + direction * step + fileCount) % fileCount;
        if (fileList[idx].isMp3) {
            cursorIdx = idx;
            startTrackFromList(gsGlobal, idx);
            return;
        }
    }
}

static void stepAudioPlayback(GSGLOBAL *gsGlobal) {
    if (!isPlaying || !mp3File) {
        pcmRingRead = pcmRingWrite = pcmRingCount = 0;
        return;
    }

    if (isPaused || !audioReady) {
        for (int b = 0; b < SPECTRUM_BANDS; b++) rawSpectrum[b] = 0.0f;
        return;
    }

    while (pcmRingCount < 16384) {
        if (mp3BytesInBuf < 4096) {
            int n = (int)fread(mp3InBuf + mp3BytesInBuf, 1, MP3_BUF_SIZE - mp3BytesInBuf, mp3File);
            mp3BytesInBuf += n;
            if (mp3BytesInBuf == 0) {
                playNextMp3(gsGlobal, +1);
                return;
            }
        }

        mp3dec_frame_info_t info;
        int samples = mp3dec_decode_frame(&mp3d, mp3InBuf, mp3BytesInBuf, pcmOut, &info);

        if (info.frame_bytes > 0) {
            mp3BytesInBuf -= info.frame_bytes;
            memmove(mp3InBuf, mp3InBuf + info.frame_bytes, mp3BytesInBuf);
        } else if (mp3BytesInBuf >= 4096) {
            mp3BytesInBuf--;
            memmove(mp3InBuf, mp3InBuf + 1, mp3BytesInBuf);
        }

        if (samples > 0) {
            if (!mp3FmtConfigured) {
                struct audsrv_fmt_t fmt;
                fmt.bits = 16;
                fmt.freq = info.hz;
                fmt.channels = info.channels;
                audsrv_set_format(&fmt);
                applyOutputVolume();

                audioSampleRate = info.hz;
                audioChannels = info.channels;
                mp3FmtConfigured = 1;
            }

            updateSpectrumFromPcm(pcmOut, samples, info.channels, info.hz);

            int pcmBytes = samples * info.channels * (int)sizeof(int16_t);
            const u8 *src = (const u8 *)pcmOut;
            for (int i = 0; i < pcmBytes && pcmRingCount < (int)sizeof(pcmRing); i++) {
                pcmRing[pcmRingWrite] = src[i];
                pcmRingWrite = (pcmRingWrite + 1) % (int)sizeof(pcmRing);
                pcmRingCount++;
            }
        } else if (info.frame_bytes == 0 && mp3BytesInBuf < 4096) {
            break;
        }
    }

    int freeSpace = audsrv_available();
    if (freeSpace > 4096) freeSpace = 4096;

    while (freeSpace >= 256 && pcmRingCount >= 256) {
        u8 tempChunk[256];
        for (int i = 0; i < 256; i++) {
            tempChunk[i] = pcmRing[pcmRingRead];
            pcmRingRead = (pcmRingRead + 1) % (int)sizeof(pcmRing);
            pcmRingCount--;
        }
        audsrv_play_audio((char *)tempChunk, 256);
        totalBytesPlayed += 256ULL;
        freeSpace -= 256;
    }
}

static int hasMp3Extension(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    return (strcasecmp(dot, ".mp3") == 0 || strncasecmp(dot, ".mp3;", 5) == 0);
}

static void scanDirectory(const char *path) {
    fileCount = 0;
    cursorIdx = 0;
    listScroll = 0;
    playingFileIndex = -1;

    DIR *dir = opendir(path);
    if (!dir) return;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && fileCount < MAX_FILES) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;

        char full[640];
        size_t len = strlen(path);
        if (len > 0 && path[len - 1] == '/')
            snprintf(full, sizeof(full), "%s%s", path, ent->d_name);
        else
            snprintf(full, sizeof(full), "%s/%s", path, ent->d_name);

        struct stat st;
        int isDir = 0;
        if (stat(full, &st) == 0) {
            isDir = S_ISDIR(st.st_mode) ? 1 : 0;
        } else {
            isDir = (ent->d_type == DT_DIR) ? 1 : 0;
        }

        int isMp3 = (!isDir && hasMp3Extension(ent->d_name));
        if (isDir || isMp3) {
            snprintf(fileList[fileCount].name, sizeof(fileList[fileCount].name), "%s", ent->d_name);
            char *semi = strchr(fileList[fileCount].name, ';');
            if (semi) *semi = '\0';
            fileList[fileCount].isDir = isDir;
            fileList[fileCount].isMp3 = isMp3;
            fileCount++;
        }
    }
    closedir(dir);
}

static void goParentDir(void) {
    size_t len = strlen(currentDir);
    if (len <= 6) return;
    if (currentDir[len - 1] == '/') currentDir[len - 1] = '\0';
    char *slash = strrchr(currentDir, '/');
    if (slash) *(slash + 1) = '\0';
    scanDirectory(currentDir);
}

static void drawModernCard(GSGLOBAL *gsGlobal, float x1, float y1, float x2, float y2,
                           u64 borderCol, u64 fillCol, u64 topAccentCol) {
    gsKit_prim_quad(gsGlobal, sx(x1), sy(y1), sx(x2), sy(y1), sx(x1), sy(y2), sx(x2), sy(y2), 1, borderCol);
    gsKit_prim_quad(gsGlobal, sx(x1 + 1.0f), sy(y1 + 1.0f), sx(x2 - 1.0f), sy(y1 + 1.0f),
                    sx(x1 + 1.0f), sy(y2 - 1.0f), sx(x2 - 1.0f), sy(y2 - 1.0f), 1, fillCol);
    gsKit_prim_quad(gsGlobal, sx(x1 + 1.0f), sy(y1 + 1.0f), sx(x2 - 1.0f), sy(y1 + 1.0f),
                    sx(x1 + 1.0f), sy(y1 + 3.0f), sx(x2 - 1.0f), sy(y1 + 3.0f), 1, topAccentCol);
}

static void drawVinylPlaceholder(GSGLOBAL *gsGlobal, float x1, float y1, float x2, float y2,
                                 u64 outerCol, u64 grooveCol, u64 labelCol, u64 holeCol) {
    gsKit_prim_quad(gsGlobal, sx(x1), sy(y1), sx(x2), sy(y1), sx(x1), sy(y2), sx(x2), sy(y2), 1, outerCol);
    float cx = (x1 + x2) * 0.5f;
    float cy = (y1 + y2) * 0.5f;

    gsKit_prim_quad(gsGlobal, sx(cx - 44), sy(cy - 44), sx(cx + 44), sy(cy - 44),
                    sx(cx - 44), sy(cy + 44), sx(cx + 44), sy(cy + 44), 1, grooveCol);
    gsKit_prim_quad(gsGlobal, sx(cx - 34), sy(cy - 34), sx(cx + 34), sy(cy - 34),
                    sx(cx - 34), sy(cy + 34), sx(cx + 34), sy(cy + 34), 1, outerCol);
    gsKit_prim_quad(gsGlobal, sx(cx - 22), sy(cy - 22), sx(cx + 22), sy(cy - 22),
                    sx(cx - 22), sy(cy + 22), sx(cx + 22), sy(cy + 22), 1, labelCol);
    gsKit_prim_quad(gsGlobal, sx(cx - 5),  sy(cy - 5),  sx(cx + 5),  sy(cy - 5),
                    sx(cx - 5),  sy(cy + 5),  sx(cx + 5),  sy(cy + 5),  1, holeCol);
}

static const unsigned char FONT5X7[128][7] = {
    [' '] = {0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    ['!'] = {0x04,0x04,0x04,0x04,0x04,0x00,0x04},
    ['"'] = {0x0A,0x0A,0x0A,0x00,0x00,0x00,0x00},
    ['#'] = {0x0A,0x1F,0x0A,0x0A,0x1F,0x0A,0x00},
    ['$'] = {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04},
    ['%'] = {0x18,0x19,0x02,0x04,0x08,0x13,0x03},
    ['&'] = {0x08,0x14,0x14,0x08,0x15,0x12,0x0D},
    [39]  = {0x04,0x04,0x08,0x00,0x00,0x00,0x00},
    ['('] = {0x02,0x04,0x08,0x08,0x08,0x04,0x02},
    [')'] = {0x08,0x04,0x02,0x02,0x02,0x04,0x08},
    ['*'] = {0x00,0x0A,0x04,0x1F,0x04,0x0A,0x00},
    ['+'] = {0x00,0x04,0x04,0x1F,0x04,0x04,0x00},
    [','] = {0x00,0x00,0x00,0x00,0x00,0x0C,0x04},
    ['-'] = {0x00,0x00,0x00,0x1F,0x00,0x00,0x00},
    ['.'] = {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C},
    ['/'] = {0x01,0x02,0x04,0x08,0x10,0x00,0x00},
    ['0'] = {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},
    ['1'] = {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
    ['2'] = {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F},
    ['3'] = {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
    ['4'] = {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},
    ['5'] = {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
    ['6'] = {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},
    ['7'] = {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
    ['8'] = {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},
    ['9'] = {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
    [':'] = {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00},
    [';'] = {0x00,0x0C,0x0C,0x00,0x0C,0x04,0x08},
    ['<'] = {0x02,0x04,0x08,0x10,0x08,0x04,0x02},
    ['='] = {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00},
    ['>'] = {0x08,0x04,0x02,0x01,0x02,0x04,0x08},
    ['?'] = {0x0E,0x11,0x01,0x02,0x04,0x00,0x04},
    ['@'] = {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E},
    ['A'] = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},
    ['B'] = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
    ['C'] = {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},
    ['D'] = {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C},
    ['E'] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},
    ['F'] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
    ['G'] = {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},
    ['H'] = {0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
    ['I'] = {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},
    ['J'] = {0x07,0x02,0x02,0x02,0x12,0x12,0x0C},
    ['K'] = {0x11,0x12,0x14,0x18,0x14,0x12,0x11},
    ['L'] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
    ['M'] = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11},
    ['N'] = {0x11,0x19,0x15,0x13,0x11,0x11,0x11},
    ['O'] = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},
    ['P'] = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},
    ['Q'] = {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D},
    ['R'] = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
    ['S'] = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},
    ['T'] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04},
    ['U'] = {0x11,0x11,0x11,0x11,0x11,0x11,0x0E},
    ['V'] = {0x11,0x11,0x11,0x11,0x11,0x0A,0x04},
    ['W'] = {0x11,0x11,0x11,0x15,0x15,0x1B,0x11},
    ['X'] = {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
    ['Y'] = {0x11,0x11,0x0A,0x04,0x04,0x04,0x04},
    ['Z'] = {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
    ['['] = {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E},
    [92]  = {0x10,0x08,0x04,0x02,0x01,0x00,0x00},
    [']'] = {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E},
    ['^'] = {0x04,0x0A,0x11,0x00,0x00,0x00,0x00},
    ['_'] = {0x00,0x00,0x00,0x00,0x00,0x00,0x1F},
    ['`'] = {0x08,0x04,0x02,0x00,0x00,0x00,0x00},
    ['a'] = {0x00,0x00,0x0E,0x01,0x0F,0x11,0x0F},
    ['b'] = {0x10,0x10,0x1E,0x11,0x11,0x11,0x1E},
    ['c'] = {0x00,0x00,0x0E,0x10,0x10,0x11,0x0E},
    ['d'] = {0x01,0x01,0x0F,0x11,0x11,0x11,0x0F},
    ['e'] = {0x00,0x00,0x0E,0x11,0x1F,0x10,0x0E},
    ['f'] = {0x06,0x08,0x1C,0x08,0x08,0x08,0x08},
    ['g'] = {0x00,0x00,0x0F,0x11,0x11,0x0F,0x01},
    ['h'] = {0x10,0x10,0x16,0x19,0x11,0x11,0x11},
    ['i'] = {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E},
    ['j'] = {0x02,0x00,0x06,0x02,0x02,0x12,0x0C},
    ['k'] = {0x10,0x10,0x12,0x14,0x18,0x14,0x12},
    ['l'] = {0x0C,0x04,0x04,0x04,0x04,0x04,0x0E},
    ['m'] = {0x00,0x00,0x1A,0x15,0x15,0x15,0x15},
    ['n'] = {0x00,0x00,0x16,0x19,0x11,0x11,0x11},
    ['o'] = {0x00,0x00,0x0E,0x11,0x11,0x11,0x0E},
    ['p'] = {0x00,0x00,0x1E,0x11,0x11,0x1E,0x10},
    ['q'] = {0x00,0x00,0x0F,0x11,0x11,0x0F,0x01},
    ['r'] = {0x00,0x00,0x16,0x19,0x10,0x10,0x10},
    ['s'] = {0x00,0x00,0x0F,0x10,0x0E,0x01,0x1E},
    ['t'] = {0x08,0x08,0x1C,0x08,0x08,0x09,0x06},
    ['u'] = {0x00,0x00,0x11,0x11,0x11,0x13,0x0D},
    ['v'] = {0x00,0x00,0x11,0x11,0x11,0x0A,0x04},
    ['w'] = {0x00,0x00,0x11,0x11,0x15,0x15,0x0A},
    ['x'] = {0x00,0x00,0x11,0x0A,0x04,0x0A,0x11},
    ['y'] = {0x00,0x00,0x11,0x11,0x0F,0x01,0x0E},
    ['z'] = {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F},
    ['{'] = {0x02,0x04,0x04,0x08,0x04,0x04,0x02},
    ['|'] = {0x04,0x04,0x04,0x04,0x04,0x04,0x04},
    ['}'] = {0x08,0x04,0x04,0x02,0x04,0x04,0x08},
    ['~'] = {0x00,0x00,0x08,0x15,0x02,0x00,0x00}
};

static void printScaledText(GSGLOBAL *gsGlobal, float x, float y, int z, float scale, u64 color, const char *str) {
    (void)z;
    float pxSize = (scale / 0.24f) * uiScaleY;
    if (pxSize < 1.5f) pxSize = 1.5f;
    float charW = pxSize * 0.82f;
    float advanceX = 6.0f * charW;
    float curX = sx(x);
    float curY = sy(y);

    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        unsigned char ch = *p;
        if (ch >= 128) ch = '?';
        const unsigned char *glyph = FONT5X7[ch];

        for (int row = 0; row < 7; row++) {
            unsigned char bits = glyph[row];
            for (int col = 0; col < 5; col++) {
                if (bits & (1 << (4 - col))) {
                    float gx1 = curX + col * charW;
                    float gy1 = curY + row * pxSize;
                    gsKit_prim_quad(gsGlobal,
                                    gx1, gy1,
                                    gx1 + charW, gy1,
                                    gx1, gy1 + pxSize,
                                    gx1 + charW, gy1 + pxSize,
                                    2, color);
                }
            }
        }
        curX += advanceX;
    }
}

int main(void) {
    initIopAndDrivers();
    padInit(0);

    GSGLOBAL *gsGlobal = gsKit_init_global();
    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC,
                D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);

    gsFontM = gsKit_init_fontm();
    applyVideoPreset(gsGlobal, videoPresetIdx);

    padPortOpen(0, 0, padBuf);
    scanDirectory(currentDir);
    if (fileCount == 0) {
        deviceIdx = 2;
        snprintf(currentDir, sizeof(currentDir), "%s", DEVICES[deviceIdx]);
        scanDirectory(currentDir);
    }

    struct padButtonStatus buttons;
    u32 prevBtns = 0;
    char hudText[160];

    u64 bgTopCol     = GS_SETREG_RGBAQ(0x0B, 0x0F, 0x17, 0x80, 0x00);
    u64 bgBotCol     = GS_SETREG_RGBAQ(0x06, 0x08, 0x0D, 0x80, 0x00);
    u64 headerCol    = GS_SETREG_RGBAQ(0x10, 0x16, 0x22, 0x80, 0x00);
    u64 cardBgCol    = GS_SETREG_RGBAQ(0x12, 0x18, 0x24, 0x80, 0x00);
    u64 modalBgCol   = GS_SETREG_RGBAQ(0x0E, 0x13, 0x1F, 0x80, 0x00);
    u64 borderCol    = GS_SETREG_RGBAQ(0x23, 0x2F, 0x42, 0x80, 0x00);
    u64 rowHoverCol  = GS_SETREG_RGBAQ(0x1B, 0x28, 0x3C, 0x80, 0x00);
    u64 lyricActive  = GS_SETREG_RGBAQ(0x1A, 0x2B, 0x3C, 0x80, 0x00);
    u64 cyanCol      = GS_SETREG_RGBAQ(0x00, 0xD8, 0xFF, 0x80, 0x00);
    u64 purpleCol    = GS_SETREG_RGBAQ(0x8E, 0x44, 0xAD, 0x80, 0x00);
    u64 goldCol      = GS_SETREG_RGBAQ(0xFF, 0xD1, 0x66, 0x80, 0x00);
    u64 dirCol       = GS_SETREG_RGBAQ(0x64, 0xDF, 0xDF, 0x80, 0x00);
    u64 textCol      = GS_SETREG_RGBAQ(0xF1, 0xF5, 0xF9, 0x80, 0x00);
    u64 mutedCol     = GS_SETREG_RGBAQ(0x64, 0x74, 0x8B, 0x80, 0x00);
    u64 barTrackCol  = GS_SETREG_RGBAQ(0x1E, 0x29, 0x3B, 0x80, 0x00);
    u64 whiteCol     = GS_SETREG_RGBAQ(0xFF, 0xFF, 0xFF, 0x80, 0x00);

    u64 themeAccents[NUM_THEMES] = {
        GS_SETREG_RGBAQ(0x1D, 0xB9, 0x54, 0x80, 0x00),
        GS_SETREG_RGBAQ(0x00, 0xE5, 0xFF, 0x80, 0x00),
        GS_SETREG_RGBAQ(0xB5, 0x17, 0x9E, 0x80, 0x00),
        GS_SETREG_RGBAQ(0xFF, 0xB7, 0x03, 0x80, 0x00)
    };

    while (1) {
        u64 accentCol = themeAccents[themeIdx];
        float screenW = (float)gsGlobal->Width;
        float screenH = (float)gsGlobal->Height;

        gsKit_clear(gsGlobal, bgBotCol);
        gsKit_prim_quad_gouraud(gsGlobal,
                                0.0f, 0.0f, screenW, 0.0f,
                                0.0f, screenH, screenW, screenH,
                                1,
                                bgTopCol, bgTopCol, bgBotCol, bgBotCol);

        int state = padGetState(0, 0);
        if (state == PAD_STATE_STABLE || state == PAD_STATE_FINDCTP1) {
            padRead(0, 0, &buttons);
            u32 newBtns = 0xFFFF ^ buttons.btns;
            u32 pressed = newBtns & ~prevBtns;
            prevBtns = newBtns;

            if (pressed & PAD_START) {
                settingsOpen = !settingsOpen;
            } else if (settingsOpen) {
                if (pressed & PAD_TRIANGLE) {
                    settingsOpen = 0;
                } else if (pressed & PAD_DOWN) {
                    settingsCursor = (settingsCursor + 1) % 4;
                } else if (pressed & PAD_UP) {
                    settingsCursor = (settingsCursor + 3) % 4;
                } else if (pressed & (PAD_RIGHT | PAD_CROSS)) {
                    if (settingsCursor == 0) {
                        videoPresetIdx = (videoPresetIdx + 1) % NUM_VIDEO_PRESETS;
                        applyVideoPreset(gsGlobal, videoPresetIdx);
                    } else if (settingsCursor == 1) {
                        themeIdx = (themeIdx + 1) % NUM_THEMES;
                    } else if (settingsCursor == 2) {
                        volIdx = (volIdx + 1) % NUM_VOL_LEVELS;
                        applyOutputVolume();
                    } else if (settingsCursor == 3) {
                        settingsOpen = 0;
                    }
                } else if (pressed & PAD_LEFT) {
                    if (settingsCursor == 0) {
                        videoPresetIdx = (videoPresetIdx - 1 + NUM_VIDEO_PRESETS) % NUM_VIDEO_PRESETS;
                        applyVideoPreset(gsGlobal, videoPresetIdx);
                    } else if (settingsCursor == 1) {
                        themeIdx = (themeIdx - 1 + NUM_THEMES) % NUM_THEMES;
                    } else if (settingsCursor == 2) {
                        volIdx = (volIdx - 1 + NUM_VOL_LEVELS) % NUM_VOL_LEVELS;
                        applyOutputVolume();
                    }
                }
            } else {
                if (pressed & PAD_RIGHT) {
                    deviceIdx = (deviceIdx + 1) % NUM_DEVICES;
                    snprintf(currentDir, sizeof(currentDir), "%s", DEVICES[deviceIdx]);
                    scanDirectory(currentDir);
                } else if (pressed & PAD_LEFT) {
                    deviceIdx = (deviceIdx - 1 + NUM_DEVICES) % NUM_DEVICES;
                    snprintf(currentDir, sizeof(currentDir), "%s", DEVICES[deviceIdx]);
                    scanDirectory(currentDir);
                } else if (pressed & PAD_SELECT) {
                    scanDirectory(currentDir);
                } else if (pressed & PAD_DOWN && fileCount > 0) {
                    if (cursorIdx + 1 < fileCount) {
                        cursorIdx++;
                        if (cursorIdx >= listScroll + VISIBLE_FILES) listScroll++;
                    }
                } else if (pressed & PAD_UP && fileCount > 0) {
                    if (cursorIdx > 0) {
                        cursorIdx--;
                        if (cursorIdx < listScroll) listScroll--;
                    }
                } else if (pressed & PAD_CROSS && fileCount > 0) {
                    if (fileList[cursorIdx].isDir) {
                        size_t len = strlen(currentDir);
                        if (len > 0 && currentDir[len - 1] == '/')
                            snprintf(currentDir, sizeof(currentDir), "%s%s/", currentDir, fileList[cursorIdx].name);
                        else
                            snprintf(currentDir, sizeof(currentDir), "%s/%s/", currentDir, fileList[cursorIdx].name);
                        scanDirectory(currentDir);
                    } else if (fileList[cursorIdx].isMp3) {
                        startTrackFromList(gsGlobal, cursorIdx);
                    }
                } else if (pressed & PAD_TRIANGLE) {
                    goParentDir();
                } else if (pressed & PAD_SQUARE) {
                    if (isPlaying) isPaused = !isPaused;
                } else if (pressed & PAD_R1) {
                    playNextMp3(gsGlobal, +1);
                } else if (pressed & PAD_L1) {
                    playNextMp3(gsGlobal, -1);
                }
            }
        }

        stepAudioPlayback(gsGlobal);

        u64 bytesPerSec = (u64)audioSampleRate * (u64)audioChannels * 2ULL;
        int elapsedMs = (bytesPerSec > 0) ? (int)((totalBytesPlayed * 1000ULL) / bytesPerSec) : 0;
        int curSec = elapsedMs / 1000;

        gsKit_prim_quad(gsGlobal, sx(14.0f), sy(10.0f), sx(626.0f), sy(10.0f),
                        sx(14.0f), sy(38.0f), sx(626.0f), sy(38.0f), 1, headerCol);
        printScaledText(gsGlobal, 22, 16, 2, 0.31f, accentCol, "PS2 MUSIC");

        float tabX = 135.0f;
        for (int d = 0; d < NUM_DEVICES; d++) {
            float tabW = 104.0f;
            if (d == deviceIdx) {
                gsKit_prim_quad(gsGlobal, sx(tabX), sy(13.0f), sx(tabX + tabW), sy(13.0f),
                                sx(tabX), sy(35.0f), sx(tabX + tabW), sy(35.0f), 1, accentCol);
                printScaledText(gsGlobal, tabX + 6, 17, 2, 0.32f, bgBotCol, DEVICE_LABELS[d]);
            } else {
                gsKit_prim_quad(gsGlobal, sx(tabX), sy(13.0f), sx(tabX + tabW), sy(13.0f),
                                sx(tabX), sy(35.0f), sx(tabX + tabW), sy(35.0f), 1, barTrackCol);
                printScaledText(gsGlobal, tabX + 6, 17, 2, 0.32f, mutedCol, DEVICE_LABELS[d]);
            }
            tabX += tabW + 5.0f;
        }

        gsKit_prim_quad(gsGlobal, sx(574.0f), sy(13.0f), sx(622.0f), sy(13.0f),
                        sx(574.0f), sy(35.0f), sx(622.0f), sy(35.0f), 1, barTrackCol);
        const char *shortRes[] = { "480i", "480p", "576i", "540p", "720p" };
        printScaledText(gsGlobal, 579, 17, 2, 0.31f, cyanCol, shortRes[videoPresetIdx]);

        drawModernCard(gsGlobal, 14.0f, 46.0f, 256.0f, 412.0f, borderCol, cardBgCol, cyanCol);
        snprintf(hudText, sizeof(hudText), "BIBLIOTECA (%d)", fileCount);
        printScaledText(gsGlobal, 24, 54, 2, 0.33f, cyanCol, hudText);

        for (int i = 0; i < VISIBLE_FILES && (listScroll + i) < fileCount; i++) {
            int idx = listScroll + i;
            float y = 80.0f + i * 29.0f;

            if (idx == cursorIdx) {
                gsKit_prim_quad(gsGlobal, sx(18.0f), sy(y - 3.0f), sx(252.0f), sy(y - 3.0f),
                                sx(18.0f), sy(y + 21.0f), sx(252.0f), sy(y + 21.0f), 1, rowHoverCol);
                gsKit_prim_quad(gsGlobal, sx(18.0f), sy(y - 3.0f), sx(21.0f), sy(y - 3.0f),
                                sx(18.0f), sy(y + 21.0f), sx(21.0f), sy(y + 21.0f), 1, accentCol);
            }

            if (fileList[idx].isDir) {
                snprintf(hudText, sizeof(hudText), "[+] %.22s", fileList[idx].name);
                printScaledText(gsGlobal, 26, y, 2, 0.33f, dirCol, hudText);
            } else {
                int active = (idx == playingFileIndex);
                snprintf(hudText, sizeof(hudText), "%s%.23s", active ? "> " : "  ", fileList[idx].name);
                printScaledText(gsGlobal, 26, y, 2, 0.33f, active ? accentCol : textCol, hudText);
            }
        }

        if (fileCount == 0) {
            printScaledText(gsGlobal, 26, 175, 2, 0.33f, mutedCol, "Nenhum MP3 encontrado");
            printScaledText(gsGlobal, 26, 200, 2, 0.32f, cyanCol, "Use ESQ/DIR para trocar aba");
        }

        drawModernCard(gsGlobal, 266.0f, 46.0f, 626.0f, 214.0f, borderCol, cardBgCol, accentCol);

        gsKit_prim_quad(gsGlobal, sx(276.0f), sy(56.0f), sx(398.0f), sy(56.0f),
                        sx(276.0f), sy(178.0f), sx(398.0f), sy(178.0f), 1, borderCol);
        if (hasCoverArt) {
            gsKit_prim_sprite_texture(gsGlobal, &coverTex,
                                      sx(278.0f), sy(58.0f), 0.0f, 0.0f,
                                      sx(396.0f), sy(176.0f), (float)COVER_DIM, (float)COVER_DIM,
                                      2, whiteCol);
        } else {
            drawVinylPlaceholder(gsGlobal, 278.0f, 58.0f, 396.0f, 176.0f,
                                 bgBotCol, barTrackCol, purpleCol, cardBgCol);
        }

        u64 badgeCol = !isPlaying ? barTrackCol : (isPaused ? goldCol : accentCol);
        u64 badgeTxt = !isPlaying ? mutedCol : bgBotCol;
        const char *statusStr = !isPlaying ? "PRONTO" : (isPaused ? "PAUSADO" : "TOCANDO");
        gsKit_prim_quad(gsGlobal, sx(408.0f), sy(56.0f), sx(488.0f), sy(56.0f),
                        sx(408.0f), sy(73.0f), sx(488.0f), sy(73.0f), 1, badgeCol);
        printScaledText(gsGlobal, 414, 58, 2, 0.31f, badgeTxt, statusStr);

        snprintf(hudText, sizeof(hudText), "%.19s", trackTitle);
        printScaledText(gsGlobal, 408, 79, 2, 0.32f, textCol, hudText);

        snprintf(hudText, sizeof(hudText), "%.21s", trackArtist);
        printScaledText(gsGlobal, 408, 102, 2, 0.33f, mutedCol, hudText);

        float specBaseX = 408.0f;
        float specBaseY = 176.0f;
        float maxBarH = 52.0f;

        for (int b = 0; b < SPECTRUM_BANDS; b++) {
            float target = rawSpectrum[b];
            if (target > smoothSpectrum[b])
                smoothSpectrum[b] = target;
            else
                smoothSpectrum[b] *= 0.85f;

            if (smoothSpectrum[b] > peakSpectrum[b])
                peakSpectrum[b] = smoothSpectrum[b];
            else
                peakSpectrum[b] *= 0.96f;

            float barH = smoothSpectrum[b] * maxBarH;
            if (barH < 2.0f) barH = 2.0f;
            float peakH = peakSpectrum[b] * maxBarH;

            float bx = specBaseX + b * 10.5f;
            gsKit_prim_quad_gouraud(gsGlobal,
                                    sx(bx), sy(specBaseY - barH),
                                    sx(bx + 7.5f), sy(specBaseY - barH),
                                    sx(bx), sy(specBaseY),
                                    sx(bx + 7.5f), sy(specBaseY),
                                    1,
                                    cyanCol, cyanCol, accentCol, accentCol);

            if (peakH > 4.0f) {
                gsKit_prim_quad(gsGlobal,
                                sx(bx), sy(specBaseY - peakH - 2.0f),
                                sx(bx + 7.5f), sy(specBaseY - peakH - 2.0f),
                                sx(bx), sy(specBaseY - peakH),
                                sx(bx + 7.5f), sy(specBaseY - peakH),
                                1, whiteCol);
            }
        }

        float progX1 = 278.0f;
        float progX2 = 562.0f;
        float progY  = 192.0f;
        float ratio = 0.0f;
        if (isPlaying && mp3File && mp3FileSize > mp3AudioStart) {
            long curPos = ftell(mp3File);
            if (curPos > mp3AudioStart) {
                ratio = (float)(curPos - mp3AudioStart) / (float)(mp3FileSize - mp3AudioStart);
                if (ratio > 1.0f) ratio = 1.0f;
            }
        }
        float fillX = progX1 + (progX2 - progX1) * ratio;

        gsKit_prim_quad(gsGlobal, sx(progX1), sy(progY), sx(progX2), sy(progY),
                        sx(progX1), sy(progY + 5.0f), sx(progX2), sy(progY + 5.0f), 1, barTrackCol);
        if (fillX > progX1 + 1.0f) {
            gsKit_prim_quad(gsGlobal, sx(progX1), sy(progY), sx(fillX), sy(progY),
                            sx(progX1), sy(progY + 5.0f), sx(fillX), sy(progY + 5.0f), 1, accentCol);
            gsKit_prim_quad(gsGlobal, sx(fillX - 3.0f), sy(progY - 2.0f), sx(fillX + 3.0f), sy(progY - 2.0f),
                            sx(fillX - 3.0f), sy(progY + 7.0f), sx(fillX + 3.0f), sy(progY + 7.0f), 1, whiteCol);
        }

        snprintf(hudText, sizeof(hudText), "%02d:%02d", curSec / 60, curSec % 60);
        printScaledText(gsGlobal, 570, 186, 2, 0.33f, textCol, hudText);

        drawModernCard(gsGlobal, 266.0f, 222.0f, 626.0f, 412.0f, borderCol, cardBgCol, purpleCol);
        printScaledText(gsGlobal, 278, 230, 2, 0.33f, purpleCol, "LETRA SINCRONIZADA");

        if (lyricCount > 0) {
            int activeIdx = -1;
            for (int i = 0; i < lyricCount; i++) {
                if (elapsedMs >= lyrics[i].timeMs) activeIdx = i;
                else break;
            }
            int startRow = (activeIdx > 2) ? activeIdx - 2 : 0;

            for (int r = 0; r < 6 && (startRow + r) < lyricCount; r++) {
                int idx = startRow + r;
                float y = 256.0f + r * 24.0f;
                int isCur = (idx == activeIdx);

                if (isCur) {
                    gsKit_prim_quad(gsGlobal, sx(272.0f), sy(y - 3.0f), sx(620.0f), sy(y - 3.0f),
                                    sx(272.0f), sy(y + 19.0f), sx(620.0f), sy(y + 19.0f), 1, lyricActive);
                    gsKit_prim_quad(gsGlobal, sx(272.0f), sy(y - 3.0f), sx(275.0f), sy(y - 3.0f),
                                    sx(272.0f), sy(y + 19.0f), sx(275.0f), sy(y + 19.0f), 1, accentCol);
                }

                snprintf(hudText, sizeof(hudText), "%.28s", lyrics[idx].text);
                printScaledText(gsGlobal, 282, y, 2,
                                isCur ? 0.34f : 0.32f,
                                isCur ? textCol : mutedCol,
                                hudText);
            }
        } else {
            printScaledText(gsGlobal, 282, 305, 2, 0.33f, mutedCol,
                            "Sem arquivo .lrc correspondente na pasta");
        }

        if (settingsOpen) {
            drawModernCard(gsGlobal, 110.0f, 92.0f, 530.0f, 356.0f, accentCol, modalBgCol, accentCol);
            printScaledText(gsGlobal, 130, 106, 2, 0.33f, accentCol, "CONFIGURACOES DE SISTEMA");
            printScaledText(gsGlobal, 130, 130, 2, 0.32f, mutedCol, "Ajuste video, tema e audio em tempo real");

            const char *optLabels[4] = {
                "Resolucao de Video:",
                "Cor de Destaque:",
                "Volume de Saida:",
                "Fechar Menu"
            };
            char optValues[4][64];
            snprintf(optValues[0], sizeof(optValues[0]), "< %s >", VIDEO_PRESETS[videoPresetIdx].label);
            snprintf(optValues[1], sizeof(optValues[1]), "< %s >", THEME_NAMES[themeIdx]);
            snprintf(optValues[2], sizeof(optValues[2]), "< %d%% >", VOL_LEVELS[volIdx]);
            snprintf(optValues[3], sizeof(optValues[3]), "[START ou /\\]");

            for (int o = 0; o < 4; o++) {
                float oy = 168.0f + o * 38.0f;
                int sel = (o == settingsCursor);

                gsKit_prim_quad(gsGlobal, sx(126.0f), sy(oy - 5.0f), sx(514.0f), sy(oy - 5.0f),
                                sx(126.0f), sy(oy + 25.0f), sx(514.0f), sy(oy + 25.0f),
                                1, sel ? rowHoverCol : barTrackCol);
                if (sel) {
                    gsKit_prim_quad(gsGlobal, sx(126.0f), sy(oy - 5.0f), sx(131.0f), sy(oy - 5.0f),
                                    sx(126.0f), sy(oy + 25.0f), sx(131.0f), sy(oy + 25.0f), 1, accentCol);
                }

                printScaledText(gsGlobal, 140, oy, 2, 0.33f, sel ? textCol : mutedCol, optLabels[o]);
                printScaledText(gsGlobal, 315, oy, 2, 0.33f, sel ? accentCol : cyanCol, optValues[o]);
            }

            printScaledText(gsGlobal, 130, 328, 2, 0.31f, goldCol,
                            "Nota: 720p requer cabo Componente ou adaptador HDMI");
        }

        printScaledText(gsGlobal, 16, 420, 2, 0.32f, mutedCol,
                        "[ESQ/DIR] Aba  [X] Tocar  [[]] Pause  [L1/R1] Faixa  [START] Config");

        gsKit_sync_flip(gsGlobal);
        gsKit_queue_exec(gsGlobal);
    }

    return 0;
}
