// AIPed v0.5.1 - plugin AML untuk GTA SA Android
// Perintah (satu baris) di file perintah:
//   id=1 anim=cower block=ped flags=0 via=task hold=1 lock=1 time=-1 target=near radius=20 say=0
// say=<angka> : memutar suara ucapan bawaan ped (ID frasa), boleh tanpa anim=
// target=player (default) : CJ
// target=near             : ped terdekat dari CJ dalam radius (meter)
// Perintah dijalankan hanya kalau nilai id berubah.
// Perintah yang sudah ada saat game dimuat diabaikan.
// STATUS: BELUM DIUJI (bagian target=near).

#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <math.h>
#include <sys/mman.h>

MYMODCFG(net.user.aiped, AIPed, 0.5, Kamu)

#define CMD_FILE  "/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/aiped_cmd.txt"
#define LOG_FILE  "/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/aiped_log.txt"
#define OFF_ENTITY_CLUMP    0x18
#define OFF_ENTITY_MATRIX   0x14   // CPlaceable::m_matrix (pointer) - VERIFIKASI
#define OFF_MATRIX_POS      0x30   // posisi di dalam CMatrix - VERIFIKASI
#define OFF_PLACEMENT_POS   0x04   // posisi cadangan kalau matrix null
#define CHECK_EVERY_FRAMES  20
#define TASK_ALLOC_SIZE     128
#define SCAN_FROM           0x3E0
#define SCAN_TO             0x4C0
#define MAX_TRACK           96
#define TRACK_MAX_AGE       60

typedef void* (*GetAnimationBlock_t)(const char*);
typedef void* (*GetAnimation_t)(const char*, const void*);
typedef void* (*BlendAnimation_t)(void*, void*, int, float);
typedef void* (*TaskNew_t)(unsigned int);
typedef void  (*RunAnimCtor_t)(void*, const char*, const char*, int, float, int, bool, bool, bool, bool);
typedef void  (*AddTaskTemp_t)(void*, void*, bool);
typedef void  (*Say_t)(void*, unsigned short, unsigned int, float, unsigned char, unsigned char, unsigned char);

static void* hGTASA = nullptr;
static GetAnimationBlock_t GetAnimationBlock = nullptr;
static GetAnimation_t      GetAnimation      = nullptr;
static BlendAnimation_t    BlendAnimation    = nullptr;
static TaskNew_t           TaskNew           = nullptr;
static RunAnimCtor_t       RunAnimCtor       = nullptr;
static AddTaskTemp_t       AddTaskTemp       = nullptr;
static Say_t               PedSay            = nullptr;

static int lastId = -1;
static int frameCounter = 0;
static int gFrame = 0;
static void* gPlayer = nullptr;

struct Tracked { void* ped; int frame; };
static Tracked tracked[MAX_TRACK];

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

static bool Readable(uintptr_t p)
{
    unsigned char v;
    return mincore((void*)(p & ~(uintptr_t)4095), 4096, &v) == 0;
}

static void Track(void* ped)
{
    int slot = 0;
    for (int i = 0; i < MAX_TRACK; i++)
    {
        if (tracked[i].ped == ped) { tracked[i].frame = gFrame; return; }
        if (!tracked[i].ped) { slot = i; tracked[slot].frame = -1000000; break; }
        if (tracked[i].frame < tracked[slot].frame) slot = i;
    }
    tracked[slot].ped = ped;
    tracked[slot].frame = gFrame;
}

static void GetPos(void* ent, float* p)
{
    uintptr_t e = (uintptr_t)ent;
    uintptr_t m = *(uintptr_t*)(e + OFF_ENTITY_MATRIX);
    if (m && Readable(m) && Readable(m + OFF_MATRIX_POS + 12))
    {
        p[0] = *(float*)(m + OFF_MATRIX_POS);
        p[1] = *(float*)(m + OFF_MATRIX_POS + 4);
        p[2] = *(float*)(m + OFF_MATRIX_POS + 8);
        return;
    }
    p[0] = *(float*)(e + OFF_PLACEMENT_POS);
    p[1] = *(float*)(e + OFF_PLACEMENT_POS + 4);
    p[2] = *(float*)(e + OFF_PLACEMENT_POS + 8);
}

static void* FindNearPed(void* player, float radius, float* outDist)
{
    float pp[3];
    GetPos(player, pp);
    if (!(fabsf(pp[0]) < 10000.0f && fabsf(pp[1]) < 10000.0f))
    { Log("posisi player aneh: %f %f %f", pp[0], pp[1], pp[2]); return nullptr; }

    void* best = nullptr;
    float bestD2 = radius * radius;
    int count = 0;
    for (int i = 0; i < MAX_TRACK; i++)
    {
        void* p = tracked[i].ped;
        if (!p || p == player) continue;
        if (gFrame - tracked[i].frame > TRACK_MAX_AGE) continue;
        count++;
        float q[3];
        GetPos(p, q);
        float dx = q[0] - pp[0], dy = q[1] - pp[1], dz = q[2] - pp[2];
        float d2 = dx*dx + dy*dy + dz*dz;
        if (d2 < bestD2) { bestD2 = d2; best = p; }
    }
    Log("ped aktif terlacak: %d, player di %.1f %.1f %.1f", count, pp[0], pp[1], pp[2]);
    if (best && outDist) *outDist = sqrtf(bestD2);
    return best;
}

// Cari pointer CPedIntelligence: objek yang field pertamanya menunjuk balik ke ped
static void* FindIntelligence(void* ped)
{
    uintptr_t base = (uintptr_t)ped;
    for (uintptr_t off = SCAN_FROM; off <= SCAN_TO; off += 4)
    {
        uintptr_t p = *(uintptr_t*)(base + off);
        if (p < 0x10000 || p >= 0xC0000000 || (p & 3)) continue;
        if (!Readable(p)) continue;
        if (*(uintptr_t*)p == base)
        {
            Log("intelligence ketemu di offset 0x%x", (unsigned)off);
            return (void*)p;
        }
    }
    return nullptr;
}

static int sayLogCount = 0;
DECL_HOOKv(AddSayEventHook, void* self, int a, short b, unsigned int c, float d,
           unsigned char e, unsigned char f2, unsigned char g)
{
    if (sayLogCount < 600)
    {
        sayLogCount++;
        Log("AddSayEvent: a=%d phrase=%d delay=%u vol=%.2f flags=%d,%d,%d",
            a, (int)b, c, d, (int)e, (int)f2, (int)g);
    }
    AddSayEventHook(self, a, b, c, d, e, f2, g);
}

DECL_HOOKv(PedProcessControl, void* self)
{
    PedProcessControl(self);
    if (self != gPlayer) Track(self);
}

DECL_HOOKv(PlayerProcessControl, void* self)
{
    PlayerProcessControl(self);
    gPlayer = self;
    gFrame++;

    if (++frameCounter < CHECK_EVERY_FRAMES) return;
    frameCounter = 0;

    FILE* f = fopen(CMD_FILE, "r");
    if (!f) return;
    char line[256] = {0};
    fgets(line, sizeof(line), f);
    fclose(f);

    char sId[16] = {0}, anim[64] = {0}, block[32] = "ped";
    char sFlags[16] = {0}, sVia[16] = "task", sHold[8] = {0}, sTime[16] = {0}, sLock[8] = {0};
    char sTarget[16] = "player", sRadius[16] = {0}, sSay[16] = {0};

    if (!Field(line, "id=", sId, sizeof(sId))) return;
    int id = atoi(sId);

    static bool firstRead = true;
    if (firstRead) { firstRead = false; lastId = id; Log("perintah lama id=%d diabaikan", id); return; }
    if (id == lastId) return;
    lastId = id;

    bool hasAnim = Field(line, "anim=", anim, sizeof(anim));
    Field(line, "block=", block, sizeof(block));
    Field(line, "via=", sVia, sizeof(sVia));
    Field(line, "target=", sTarget, sizeof(sTarget));
    int flags  = Field(line, "flags=", sFlags, sizeof(sFlags)) ? atoi(sFlags) : 0;
    int hold   = Field(line, "hold=",  sHold,  sizeof(sHold))  ? atoi(sHold)  : 1;
    int timeMs = Field(line, "time=",  sTime,  sizeof(sTime))  ? atoi(sTime)  : -1;
    int lock   = Field(line, "lock=",  sLock,  sizeof(sLock))  ? atoi(sLock)  : 1;
    float radius = Field(line, "radius=", sRadius, sizeof(sRadius)) ? (float)atof(sRadius) : 20.0f;
    int say = Field(line, "say=", sSay, sizeof(sSay)) ? atoi(sSay) : -1;

    void* target = self;
    if (strcmp(sTarget, "near") == 0)
    {
        float dist = 0;
        target = FindNearPed(self, radius, &dist);
        if (!target) { Log("id=%d: tidak ada ped dalam radius %.1f", id, radius); return; }
        Log("id=%d: ped terdekat jarak %.1f m", id, dist);
    }

    if (say >= 0)
    {
        if (!PedSay) Log("id=%d: CPed::Say tidak tersedia", id);
        else
        {
            Log("id=%d: say %d", id, say);
            PedSay(target, (unsigned short)say, 0, 1.0f, 0, 0, 0);
            Log("id=%d: say selesai", id);
        }
    }

    if (!hasAnim) { if (say < 0) Log("id=%d: anim kosong", id); return; }

    if (strcmp(sVia, "blend") == 0)
    {
        void* clump = *(void**)((uintptr_t)target + OFF_ENTITY_CLUMP);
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
    void* intel = FindIntelligence(target);
    if (!intel) { Log("id=%d: intelligence tidak ketemu", id); return; }

    Log("id=%d: membuat task '%s' (blok %s, flags %d, hold %d, lock %d, time %d, target %s)",
        id, anim, block, flags, hold, lock, timeMs, sTarget);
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
    uintptr_t aPedP  = aml->GetSym(hGTASA, "_ZN4CPed14ProcessControlEv");
    uintptr_t aNew   = aml->GetSym(hGTASA, "_ZN5CTasknwEj");
    uintptr_t aCtor  = aml->GetSym(hGTASA, "_ZN23CTaskSimpleRunNamedAnimC1EPKcS1_ifibbbb");
    uintptr_t aAdd   = aml->GetSym(hGTASA, "_ZN16CPedIntelligence24AddTaskEventResponseTempEP5CTaskb");
    uintptr_t aSay   = aml->GetSym(hGTASA, "_ZN4CPed3SayEtjfhhh");
    uintptr_t aAddSay = aml->GetSym(hGTASA, "_ZN23CAEPedSpeechAudioEntity11AddSayEventEisjfhhh");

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
    PedSay            = (Say_t)aSay;

    Log("AIPed v0.5.1 aktif (taskNew=%u ctor=%u addTask=%u pedProc=%u say=%u)",
        (unsigned)aNew, (unsigned)aCtor, (unsigned)aAdd, (unsigned)aPedP, (unsigned)aSay);
    HOOK(PlayerProcessControl, aProc);
    if (aAddSay) { HOOK(AddSayEventHook, aAddSay); Log("pencatat AddSayEvent aktif"); }
    else Log("AddSayEvent tidak ketemu: pencatat suara tidak aktif");
    if (aPedP) HOOK(PedProcessControl, aPedP);
    else Log("CPed::ProcessControl tidak ketemu: target=near tidak bisa dipakai");
}
