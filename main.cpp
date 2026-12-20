// AIPed v0.1 - plugin AML untuk GTA SA Android
// Membaca file perintah, lalu memutar animasi bawaan game pada player (CJ).
// Format file perintah (satu baris):
//   id=1 anim=handsup block=ped flags=1
// Plugin hanya menjalankan perintah kalau nilai id berubah.
// STATUS: BELUM DIUJI.

#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

MYMODCFG(net.user.aiped, AIPed, 0.1, Kamu)

// ---------------- PENGATURAN ----------------
#define CMD_FILE  "/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/aiped_cmd.txt"
#define LOG_FILE  "/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/aiped_log.txt"
#define OFF_ENTITY_CLUMP  0x18   // CEntity::m_pRwObject (RpClump*) - VERIFIKASI
#define CHECK_EVERY_FRAMES 20
// --------------------------------------------

typedef void* (*GetAnimationBlock_t)(const char*);
typedef void* (*GetAnimation_t)(const char*, const void*);
typedef void* (*BlendAnimation_t)(void* clump, void* hier, int flags, float blend);

static void* hGTASA = nullptr;
static GetAnimationBlock_t GetAnimationBlock = nullptr;
static GetAnimation_t      GetAnimation      = nullptr;
static BlendAnimation_t    BlendAnimation    = nullptr;

static int lastId = -1;
static int frameCounter = 0;

static void Log(const char* fmt, ...)
{
    FILE* f = fopen(LOG_FILE, "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static bool Field(const char* line, const char* key, char* out, size_t n)
{
    const char* p = strstr(line, key);
    if (!p) return false;
    p += strlen(key);
    size_t i = 0;
    while (*p && *p != ' ' && *p != '\n' && *p != '\r' && i < n - 1) out[i++] = *p++;
    out[i] = 0;
    return i > 0;
}

DECL_HOOKv(PlayerProcessControl, void* self)
{
    PlayerProcessControl(self);

    if (++frameCounter < CHECK_EVERY_FRAMES) return;
    frameCounter = 0;

    FILE* f = fopen(CMD_FILE, "r");
    if (!f) return;
    char line[256] = {0};
    fgets(line, sizeof(line), f);
    fclose(f);

    char sId[16] = {0}, anim[64] = {0}, block[32] = "ped", sFlags[16] = {0};
    if (!Field(line, "id=", sId, sizeof(sId))) return;
    int id = atoi(sId);
    if (id == lastId) return;
    lastId = id;

    if (!Field(line, "anim=", anim, sizeof(anim))) { Log("id=%d: anim kosong", id); return; }
    Field(line, "block=", block, sizeof(block));
    int flags = 1;
    if (Field(line, "flags=", sFlags, sizeof(sFlags))) flags = atoi(sFlags);

    void* clump = *(void**)((uintptr_t)self + OFF_ENTITY_CLUMP);
    if (!clump) { Log("id=%d: clump null", id); return; }

    void* blk = GetAnimationBlock(block);
    if (!blk) { Log("id=%d: blok '%s' tidak ketemu", id, block); return; }

    void* hier = GetAnimation(anim, blk);
    if (!hier) { Log("id=%d: anim '%s' tidak ada di blok '%s'", id, anim, block); return; }

    BlendAnimation(clump, hier, flags, 4.0f);
    Log("id=%d: memutar '%s' (blok %s, flags %d)", id, anim, block, flags);
}

extern "C" void OnModLoad()
{
    logger->SetTag("AIPed");

    hGTASA = aml->GetLibHandle("libGTASA.so");
    if (!hGTASA) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    uintptr_t aBlock = aml->GetSym(hGTASA, "_ZN12CAnimManager17GetAnimationBlockEPKc");
    uintptr_t aAnim  = aml->GetSym(hGTASA, "_ZN12CAnimManager12GetAnimationEPKcPK10CAnimBlock");
    uintptr_t aBlend = aml->GetSym(hGTASA, "_ZN12CAnimManager14BlendAnimationEP7RpClumpP19CAnimBlendHierarchyif");
    uintptr_t aProc  = aml->GetSym(hGTASA, "_ZN10CPlayerPed14ProcessControlEv");

    if (!aBlock || !aAnim || !aBlend || !aProc)
    {
        logger->Error("Ada simbol yang tidak ketemu");
        Log("OnModLoad gagal: block=%u anim=%u blend=%u proc=%u",
            (unsigned)aBlock, (unsigned)aAnim, (unsigned)aBlend, (unsigned)aProc);
        return;
    }

    GetAnimationBlock = (GetAnimationBlock_t)aBlock;
    GetAnimation      = (GetAnimation_t)aAnim;
    BlendAnimation    = (BlendAnimation_t)aBlend;

    HOOK(PlayerProcessControl, aProc);
    Log("AIPed aktif");
    logger->Info("AIPed aktif");
}
