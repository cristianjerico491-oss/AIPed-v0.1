// AIPed v0.3 - plugin AML untuk GTA SA Android
// Perintah (satu baris) di file perintah:
//   id=1 anim=handsup block=ped flags=0 via=task hold=1 lock=1 time=-1
// via=task : animasi dipasang sebagai task (bertahan)
// via=blend: cara lama (BlendAnimation langsung)
// Perintah dijalankan hanya kalau nilai id berubah.
// Perintah yang sudah ada saat game dimuat diabaikan.
// STATUS: BELUM DIUJI.

#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/mman.h>

MYMODCFG(net.user.aiped, AIPed, 0.3, Kamu)

#define CMD_FILE  "/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/aiped_cmd.txt"
#define LOG_FILE  "/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/aiped_log.txt"
#define OFF_ENTITY_CLUMP    0x18
#define CHECK_EVERY_FRAMES  20
#define TASK_ALLOC_SIZE     128
#define SCAN_FROM           0x3E0
#define SCAN_TO             0x4C0

typedef void* (*GetAnimationBlock_t)(const char*);
typedef void* (*GetAnimation_t)(const char*, const void*);
typedef void* (*BlendAnimation_t)(void*, void*, int, float);
typedef void* (*TaskNew_t)(unsigned int);
typedef void  (*RunAnimCtor_t)(void*, const char*, const char*, int, float, int, bool, bool, bool, bool);
typedef void  (*AddTaskTemp_t)(void*, void*, bool);

static void* hGTASA = nullptr;
static GetAnimationBlock_t GetAnimationBlock = nullptr;
static GetAnimation_t      GetAnimation      = nullptr;
static BlendAnimation_t    BlendAnimation    = nullptr;
static TaskNew_t           TaskNew           = nullptr;
static RunAnimCtor_t       RunAnimCtor       = nullptr;
static AddTaskTemp_t       AddTaskTemp       = nullptr;

static int lastId = -1;
static int frameCounter = 0;
static void* cachedPed = nullptr;
static void* cachedIntel = nullptr;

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

// Cek apakah alamat berada di halaman memori yang dipetakan (aman dibaca)
static bool Readable(uintptr_t p)
{
    unsigned char v;
    return mincore((void*)(p & ~(uintptr_t)4095), 4096, &v) == 0;
}

// Cari pointer CPedIntelligence: objek yang field pertamanya menunjuk balik ke ped
static void* FindIntelligence(void* ped)
{
    if (ped == cachedPed && cachedIntel) return cachedIntel;
    uintptr_t base = (uintptr_t)ped;
    for (uintptr_t off = SCAN_FROM; off <= SCAN_TO; off += 4)
    {
        uintptr_t p = *(uintptr_t*)(base + off);
        if (p < 0x10000 || p >= 0xC0000000 || (p & 3)) continue;
        if (!Readable(p)) continue;
        if (*(uintptr_t*)p == base)
        {
            Log("intelligence ketemu di offset 0x%x", (unsigned)off);
            cachedPed = ped;
            cachedIntel = (void*)p;
            return cachedIntel;
        }
    }
    return nullptr;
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

    char sId[16] = {0}, anim[64] = {0}, block[32] = "ped";
    char sFlags[16] = {0}, sVia[16] = "task", sHold[8] = {0}, sTime[16] = {0}, sLock[8] = {0};

    if (!Field(line, "id=", sId, sizeof(sId))) return;
    int id = atoi(sId);

    static bool firstRead = true;
    if (firstRead) { firstRead = false; lastId = id; Log("perintah lama id=%d diabaikan", id); return; }
    if (id == lastId) return;
    lastId = id;

    if (!Field(line, "anim=", anim, sizeof(anim))) { Log("id=%d: anim kosong", id); return; }
    Field(line, "block=", block, sizeof(block));
    Field(line, "via=", sVia, sizeof(sVia));
    int flags  = Field(line, "flags=", sFlags, sizeof(sFlags)) ? atoi(sFlags) : 0;
    int hold   = Field(line, "hold=",  sHold,  sizeof(sHold))  ? atoi(sHold)  : 1;
    int timeMs = Field(line, "time=",  sTime,  sizeof(sTime))  ? atoi(sTime)  : -1;
    int lock   = Field(line, "lock=",  sLock,  sizeof(sLock))  ? atoi(sLock)  : 1;

    if (strcmp(sVia, "blend") == 0)
    {
        void* clump = *(void**)((uintptr_t)self + OFF_ENTITY_CLUMP);
        if (!clump) { Log("id=%d: clump null", id); return; }
        void* blk = GetAnimationBlock(block);
        if (!blk) { Log("id=%d: blok '%s' tidak ketemu", id, block); return; }
        void* hier = GetAnimation(anim, blk);
        if (!hier) { Log("id=%d: anim '%s' tidak ada", id, anim); return; }
        BlendAnimation(clump, hier, flags, 4.0f);
        Log("id=%d: blend '%s' (blok %s, flags %d)", id, anim, block, flags);
        return;
    }

    if (!TaskNew || !RunAnimCtor || !AddTaskTemp)
    { Log("id=%d: fungsi task tidak tersedia", id); return; }

    Log("id=%d: mencari intelligence", id);
    void* intel = FindIntelligence(self);
    if (!intel) { Log("id=%d: intelligence tidak ketemu", id); return; }

    Log("id=%d: membuat task '%s' (blok %s, flags %d, hold %d, lock %d, time %d)",
        id, anim, block, flags, hold, lock, timeMs);
    void* mem = TaskNew(TASK_ALLOC_SIZE);
    if (!mem) { Log("id=%d: alokasi task gagal", id); return; }
    Log("id=%d: alokasi ok", id);
    RunAnimCtor(mem, anim, block, flags, 4.0f, timeMs, lock != 0, false, false, hold != 0);
    Log("id=%d: ctor selesai", id);
    AddTaskTemp(intel, mem, false);
    Log("id=%d: task dipasang", id);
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
    uintptr_t aNew   = aml->GetSym(hGTASA, "_ZN5CTasknwEj");
    uintptr_t aCtor  = aml->GetSym(hGTASA, "_ZN23CTaskSimpleRunNamedAnimC1EPKcS1_ifibbbb");
    uintptr_t aAdd   = aml->GetSym(hGTASA, "_ZN16CPedIntelligence24AddTaskEventResponseTempEP5CTaskb");

    if (!aBlock || !aAnim || !aBlend || !aProc)
    {
        Log("OnModLoad gagal: block=%u anim=%u blend=%u proc=%u",
            (unsigned)aBlock, (unsigned)aAnim, (unsigned)aBlend, (unsigned)aProc);
        return;
    }

    GetAnimationBlock = (GetAnimationBlock_t)aBlock;
    GetAnimation      = (GetAnimation_t)aAnim;
    BlendAnimation    = (BlendAnimation_t)aBlend;
    TaskNew           = (TaskNew_t)aNew;
    RunAnimCtor       = (RunAnimCtor_t)aCtor;
    AddTaskTemp       = (AddTaskTemp_t)aAdd;

    Log("AIPed v0.3 aktif (taskNew=%u ctor=%u addTask=%u)",
        (unsigned)aNew, (unsigned)aCtor, (unsigned)aAdd);
    HOOK(PlayerProcessControl, aProc);
}
