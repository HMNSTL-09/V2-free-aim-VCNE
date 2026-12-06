// FreeaimlikeVCNE - Free Aim for GTA VC Android with an over-the-shoulder aim camera.
// Based on the behaviour of "Free Aim VC" 1.4.0 (re-implemented) + new camera offset options.
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <android/log.h>

// Independent debug log (works even if AML's logger does not): /sdcard/Documents/FreeaimlikeVCNE_debug.txt + logcat
static char gLogPath[512] = {0};     // filled in OnModLoad: <AML config dir>/FreeaimlikeVCNE_debug.txt (the game can always write there)
static void DbgLog(const char* fmt, ...) {
    char buf[512]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    __android_log_print(ANDROID_LOG_INFO, "FreeaimlikeVCNE", "%s", buf);
    const char* paths[] = { gLogPath, "/sdcard/Documents/FreeaimlikeVCNE_debug.txt", "/sdcard/FreeaimlikeVCNE_debug.txt" };
    for (const char* path : paths) { if (!path[0]) continue; FILE* f = fopen(path, "a"); if (f) { fprintf(f, "%s\n", buf); fclose(f); break; } }
}
static bool gDebug = true;           // [Preferences] Debug=1 -> periodic status lines in the log
__attribute__((constructor)) static void OnLibLoaded() { DbgLog("libFreeaimlikeVCNE.so loaded (static constructor)"); }

MYMODCFG(FreeaimlikeVCNE, Free Aim Like VCNE, 1.5.2, FreeAimVC)

struct CVector { float x, y, z; };

// AML's logger can be null; never call it directly (a null deref inside a hook = game crash).
#define LOGI(...) do { if (logger) logger->Info(__VA_ARGS__); DbgLog(__VA_ARGS__); } while (0)
#define LOGE(...) do { if (logger) logger->Error(__VA_ARGS__); DbgLog(__VA_ARGS__); } while (0)

// ---------------------------------------------------------------- config
struct Cfg {
    bool  Enabled = true;
    float Sensitivity = 1.0f;
    bool  InvertX = false, InvertY = false;
    float RightZoneStartX = 0.5f;
    float AimOffsetX = 0.0f, AimOffsetY = 0.0f;
    bool  FixAimOffset = true, SwipeWhileFiring = true, IgnoreTouchOnButtons = true, OnlyWhenAiming = true;
    // new camera options
    bool  CamEnabled = true;
    float CamOffsetX = 0.60f;   // metres to the right (negative = left shoulder)
    float CamHeight  = 0.25f;   // metres up (negative = down)
    float CamDistance = 0.0f;   // metres; + = farther behind, - = closer
} g;
static bool nativeAim[64], freeAimFirst[64], aimButton[64];

// ---------------------------------------------------------------- game symbols
static void*  (*GetPad)(int);
static bool*  useMouse3rd;
static float* newMouse;            // CPad::NewMouseControllerState
static float* mobileAdjust;        // Mobile_AdjustCam (2 floats)
static char*  theCamera;
static float *accelH, *accelV, *chairX, *chairY, *prefsLookSens, *timeStep, *drawFov, *drawAspect;
static int   (*PointerGetButton)(int, int);
static int   (*PointerGetCoords)(int, int*, int*, float*);
static int   (*ScreenW)(); static int (*ScreenH)();
static int   (*IsMouseInverted)();
static void** gTouchscreen;
static int   (*GetButtonAt)(void*, float, float);
static int   (*GetHUDElementAt)(void*, float, float);
static int   (*GetTarget)(void*);
static void* (*FindPlayerPed)();
static bool  (*CWorld_LOS)(const CVector&, const CVector&, void*, void*&, bool,bool,bool,bool,bool,bool,bool,bool);
static uint32_t* frameCounter;

// originals
static void (*CCam_Process_o)(void*);
static void (*FPWM_o)(void*, const CVector&, float, float, float);
static int  (*GetWeapon_o)(void*);
static void (*CamControl_o)(void*);
static void (*ProcessPlayerWeapon_o)(void*, void*);
static void (*SetNewPlayerWeaponMode_o)(void*, short, short, short);
static bool (*CanPlayerTarget_o)();
static void (*Find3rd_o)(void*, float, CVector, CVector&, CVector&);

// ---------------------------------------------------------------- touch state
struct Slot { uint8_t used, own, fireCand, swiping, claimed, pad[3]; int lastX, lastY, prevX, prevY; };
static Slot slots[4];
static int  fireFinger = -1;
static bool fireSwipeActive = false;

static inline char* P(void* p, int off) { return (char*)p + off; }

// The original mod's check is  (unsigned)(state - 58) + 5 overflowing  ==  state in [54..57]  -> "ped is busy, leave it alone".
// (An earlier port inverted this and required state 58..62, which is never true while idle: no lock-on button, no free aim.)
static bool PedAiming(void* ped) {
    if (!ped) return false;
    int st = *(int*)P(ped, 580);
    return !(st >= 54 && st <= 57);
}
static bool PedWeaponType(void* ped, unsigned& type, unsigned& slot) {
    slot = *(uint8_t*)P(ped, 1284); if (slot > 12) return false;
    type = *(unsigned*)P(ped, 1032 + 24 * slot); return type < 64;
}

static void UpdateMouseCamFlag() {
    if (!g.Enabled) return;
    bool use = false, stateOk = true;
    if (FindPlayerPed) stateOk = PedAiming(FindPlayerPed());
    if (stateOk) {
        auto weaponCheck = [&]() {
            use = true;
            void* p = FindPlayerPed ? FindPlayerPed() : nullptr; unsigned t, s;
            if (p && PedWeaponType(p, t, s)) use = !nativeAim[t];
        };
        if (g.OnlyWhenAiming) {
            void* pad = GetPad(0);
            if (pad && GetTarget && GetTarget(pad)) weaponCheck();
        } else weaponCheck();
    }
    *useMouse3rd = use;
}

// ---------------------------------------------------------------- hooks
static uint32_t dbgFpwmCalls = 0;
static void Heartbeat() {
    static uint32_t n = 0;
    if (!gDebug || (++n % 240) != 0) return;
    void* ped = FindPlayerPed ? FindPlayerPed() : nullptr;
    void* pad = GetPad ? GetPad(0) : nullptr;
    unsigned t = 0, sl = 0; bool okW = ped && PedWeaponType(ped, t, sl);
    DbgLog("hb: enabled=%d pedState=%d aiming=%d getTarget=%d weapon=%u(ok=%d) useMouse3rd=%d fpwmCalls=%u fireSwipe=%d",
        g.Enabled, ped ? *(int*)P(ped, 580) : -1, PedAiming(ped), (pad && GetTarget) ? GetTarget(pad) : -1,
        t, okW, useMouse3rd ? (int)*useMouse3rd : -1, dbgFpwmCalls, (int)fireSwipeActive);
}
static void CCam_Process_h(void* self) {
    UpdateMouseCamFlag();
    Heartbeat();
    if (fireFinger >= 0 && PointerGetButton(fireFinger, 0) <= 1) {
        fireSwipeActive = false; slots[fireFinger & 3].claimed = 0; fireFinger = -1;
    }
    CCam_Process_o(self);
}
static void CamControl_h(void* self) { UpdateMouseCamFlag(); CamControl_o(self); }

static int GetWeapon_h(void* pad) {
    int r = GetWeapon_o(pad);
    if (pad && !r && fireSwipeActive && *(uint16_t*)P(pad, 240) == 0) r = 255;
    return r;
}

static void ProcessPlayerWeapon_h(void* self, void* pad) {
    UpdateMouseCamFlag();
    ProcessPlayerWeapon_o(self, pad);
    if (!pad || !self || !g.Enabled || !GetTarget || !FindPlayerPed) return;
    void* ped = FindPlayerPed();
    if (!ped || !PedAiming(ped)) return;
    if (!GetTarget(pad)) return;
    ped = FindPlayerPed(); unsigned t, s;
    if (!ped || !PedWeaponType(ped, t, s)) return;
    if (freeAimFirst[t] && *(int*)P(self, 580) == 12) *(int*)P(self, 580) = 1;   // same as original: only SNIPER state(12) -> 1
}

static void SetNewPlayerWeaponMode_h(void* self, short mode, short a, short b) {
    if (mode == 34 && g.Enabled && FindPlayerPed) {
        void* p = FindPlayerPed();
        if (p && PedAiming(p)) {
            p = FindPlayerPed(); unsigned t, s;
            if (p && PedWeaponType(p, t, s) && freeAimFirst[t]) return;
        }
    }
    SetNewPlayerWeaponMode_o(self, mode, a, b);
}

static bool CanPlayerTarget_h() {
    if (CanPlayerTarget_o()) return true;
    if (!g.Enabled || !g.OnlyWhenAiming || !FindPlayerPed) return false;
    void* p = FindPlayerPed(); if (!p || !PedAiming(p)) return false;
    p = FindPlayerPed(); unsigned t, s; if (!p || !PedWeaponType(p, t, s)) return false;
    if (!aimButton[t]) return false;
    int ammo = *(int*)P(p, 1044 + 24 * s);
    return ammo > 0 || t < 12;
}

static void Find3rd_h(void* cam, float dist, CVector pos, CVector& src, CVector& tgt) {
    bool fix = g.FixAimOffset && theCamera;
    float oldX = chairX ? *chairX : 0, oldY = chairY ? *chairY : 0;
    if (fix) {
        char* c = theCamera + 456 * (*(uint8_t*)(theCamera + 118));
        float fov = *(float*)(c + 572);
        float rfov = fov;
        if (drawFov && *drawFov > 5.0f && *drawFov < 170.0f) rfov = *drawFov;
        int w = ScreenW(), h = ScreenH();
        if (fov > 5.0f && fov < 170.0f && w >= 1 && h >= 1) {
            const float rad = 0.017453292f;
            float scrAsp = (float)(unsigned)w / (float)(unsigned)h;
            float gameAsp = scrAsp;
            if (drawAspect && *drawAspect > 0.5f && *drawAspect < 4.0f) gameAsp = *drawAspect;
            float t = tanf(rfov * 0.5f * rad);
            float xs = 2.0f * (oldX + g.AimOffsetX - 0.5f);
            float ys = 2.0f * (0.5f - (oldY + g.AimOffsetY));
            float ax = atanf(t * xs), ay = atanf(t * ys / scrAsp);
            float dy = fov * 0.9f * rad, dx = fov * (gameAsp * 0.9f) * rad;
            *chairX = ax / dx + 0.5f;
            *chairY = 0.5f - ay / dy;
        }
    }
    Find3rd_o(cam, dist, pos, src, tgt);
    if (chairX) *chairX = oldX;
    if (chairY) *chairY = oldY;
}

// ---- Process_FollowPedWithMouse : touch -> mouse conversion + shoulder camera
static float camRamp = 0.0f; static uint32_t lastFrame = 0;

static void FPWM_h(void* self, const CVector& target, float p2, float p3, float p4) {
    static bool logged = false;
    if (!logged) { logged = true; DbgLog("FollowPedWithMouse called (mouse camera active)"); }

    dbgFpwmCalls++;
    void* pad = GetPad(0);
    uint16_t savedPad240 = pad ? *(uint16_t*)P(pad, 240) : 0;
    float adjX = mobileAdjust[0], adjY = mobileAdjust[1];

    void* ts = gTouchscreen ? *gTouchscreen : nullptr;
    float tsScale = ts ? *(float*)P(ts, 400) : 1.0f;
    if (tsScale < 0.01f) tsScale = 1.0f;

    float sens = 1.0f;
    if (prefsLookSens && *prefsLookSens > 0.01f && *prefsLookSens < 20.0f) sens = *prefsLookSens;

    int screenW = ScreenW();
    bool fireHeld = false;
    if (pad && g.SwipeWhileFiring && GetWeapon_o) fireHeld = GetWeapon_o(pad) != 0;

    float sumDx = 0, sumDy = 0; bool hasOwn = false;
    for (int i = 0; i < 4; i++) {
        Slot& s = slots[i];
        int st = PointerGetButton(i, 0);
        int x = 0, y = 0;
        bool ok = st >= 2 && PointerGetCoords(i, &x, &y, nullptr);
        if (!ok) {
            if (s.claimed == 1) {
                s.claimed = 0;
                if (fireFinger == i) fireSwipeActive = false;
                fireFinger = -1;
            }
            memset(&s, 0, sizeof(s));
            continue;
        }
        if (st != 2 && s.used) {
            // existing touch
            bool apply = false;
            if (s.own) apply = true;
            else if (s.fireCand == 1) {
                bool claim = fireFinger < 0 && !s.claimed && fireHeld;
                if (claim) { s.claimed = 1; fireFinger = i; fireSwipeActive = true; }
                if (s.claimed) {
                    if (s.swiping) apply = true;
                    else if (abs(x - s.lastX) > 10 || abs(y - s.lastY) >= 11) { s.swiping = 1; apply = true; }
                }
            }
            if (apply) { sumDx += (float)(x - s.prevX); sumDy += (float)(y - s.prevY); hasOwn = true; }
            s.prevX = x; s.prevY = y;
        } else {
            // new touch
            s.used = 1; s.swiping = 0;
            s.lastX = s.prevX = x; s.lastY = s.prevY = y;
            float fx = (float)x, fy = (float)y;
            bool onButton = false;
            if (g.IgnoreTouchOnButtons && ts) {
                float lw = (float)screenW * 0.3f, lh = (float)ScreenH() * 0.5f;
                void** table = (void**)P(ts, 0x14);
                auto small = [&](int (*fn)(void*, float, float)) {
                    if (!fn) return false;
                    unsigned idx = (unsigned)fn(ts, fx, fy);
                    if (idx > 42 || !table[idx]) return false;
                    void* e = table[idx];
                    return *(float*)P(e, 12) <= lw && *(float*)P(e, 16) <= lh;
                };
                onButton = small(GetButtonAt) || small(GetHUDElementAt);
            }
            bool right = g.RightZoneStartX * (float)screenW < fx;
            s.own = right && !onButton;
            s.fireCand = right && onButton;
            s.claimed = 0;
        }
    }

    float mx = 0, my = 0;
    float ax, ay;
    if (hasOwn) {
        if (!IsMouseInverted()) sumDy = -sumDy;
        ax = (sumDx * -0.014f) / tsScale * sens;
        ay = sens * ((sumDy * 0.014f) / tsScale);
        mobileAdjust[0] = mobileAdjust[1] = 0;
    } else { ax = adjX; ay = adjY; }
    if (hasOwn || ax != 0 || ay != 0) {
        float vA = *accelV, hA = *accelH, ts2 = *timeStep;
        float d0 = vA * 4.0f * 0.875f; if (vA < 1e-4f) d0 = 0.00875f;
        if (ts2 < 0.1f) ts2 = 1.0f;
        d0 *= ts2;
        float d1 = hA * 2.5f * 0.875f; if (hA < 1e-4f) d1 = 0.00546875f;
        d1 *= ts2;
        float v = -ay / d0, h = -ax / d1;
        my = g.Sensitivity * v; if (g.InvertY) my = -my;
        mx = g.Sensitivity * h; if (g.InvertX) mx = -mx;
        if (mx > 300) mx = 300; if (my > 300) my = 300;
        if (mx < -300) mx = -300; if (my < -300) my = -300;
    }
    newMouse[2] = mx; newMouse[3] = my;

    // ---------------- shoulder camera (target shifted before the original runs)
    const CVector* tgt = &target;
    CVector shifted;
    float camK = 0;
    if (g.CamEnabled) {
        uint32_t f = frameCounter ? *frameCounter : lastFrame + 1;
        if (f - lastFrame > 3) camRamp = 0;
        lastFrame = f;
        camRamp += (1.0f - camRamp) * 0.15f; camK = camRamp;
        float* fr = (float*)P(self, 356);           // CCam::Front (previous frame)
        float len = sqrtf(fr[0] * fr[0] + fr[1] * fr[1]);
        float rx = 0, ry = 0;
        if (len > 1e-3f) { rx = fr[1] / len; ry = -fr[0] / len; }
        float off = g.CamOffsetX * camK;
        if (CWorld_LOS && off != 0.0f) {                 // keep the camera out of walls on the shoulder side
            alignas(16) char colPoint[256]; void* ent = nullptr;
            CVector to = { target.x + rx * (off + (off > 0 ? 0.35f : -0.35f)), target.y + ry * (off + (off > 0 ? 0.35f : -0.35f)), target.z };
            if (CWorld_LOS(target, to, colPoint, ent, true, false, false, false, false, true, false, true)) {
                float* cp = (float*)colPoint;
                float hit = sqrtf((cp[0]-target.x)*(cp[0]-target.x) + (cp[1]-target.y)*(cp[1]-target.y));
                float lim = hit - 0.35f; if (lim < 0) lim = 0;
                if (fabsf(off) > lim) off = off > 0 ? lim : -lim;
            }
        }
        shifted = { target.x + rx * off, target.y + ry * off, target.z + g.CamHeight * camK };
        tgt = &shifted;
    }

    if (pad) *(uint16_t*)P(pad, 240) = 0;
    FPWM_o(self, *tgt, p2, p3, p4);
    if (pad) *(uint16_t*)P(pad, 240) = savedPad240;
    newMouse[2] = newMouse[3] = 0;

    if (g.CamEnabled && g.CamDistance != 0.0f) {      // push camera back / pull closer along view direction
        float* fr = (float*)P(self, 356); float* src = (float*)P(self, 368);
        float d = g.CamDistance * camK;
        src[0] -= fr[0] * d; src[1] -= fr[1] * d; src[2] -= fr[2] * d;
    }
}

// ---------------------------------------------------------------- setup
static void ParseList(const char* key, const char* def, bool* out) {
    char buf[200] = {0};
    cfg->Bind(key, def, "Preferences")->GetString(buf, sizeof(buf));
    memset(out, 0, 64);
    for (char* t = strtok(buf, ", "); t; t = strtok(nullptr, ", ")) { unsigned v = atoi(t); if (v < 64) out[v] = true; }
}

template <class T> static T Sym(void* h, const char* n) { return (T)aml->GetSym(h, n); }

extern "C" __attribute__((visibility("default"))) void OnModLoad() {
    if (aml) { const char* cp = aml->GetConfigPath(); if (cp && cp[0]) snprintf(gLogPath, sizeof(gLogPath), "%s/FreeaimlikeVCNE_debug.txt", cp); }
    DbgLog("OnModLoad start, aml=%p logger=%p cfg=%p", (void*)aml, (void*)logger, (void*)cfg);
    if (!aml) { DbgLog("ERROR: AML interface is null"); return; }
    DbgLog("log file: %s", gLogPath);
    if (logger) logger->SetTag("FreeaimlikeVCNE");
    void* h = aml->GetLibHandle("libGTAVC.so");
    if (!h) { LOGE("ERROR: libGTAVC.so not found"); return; }

    #define REQ(var, type, name) var = Sym<type>(h, name); if (!var) { LOGE("ERROR missing symbol: %s", name); return; }
    REQ(GetPad, void*(*)(int), "_ZN4CPad6GetPadEi")
    REQ(useMouse3rd, bool*, "_ZN7CCamera20m_bUseMouse3rdPersonE")
    REQ(newMouse, float*, "_ZN4CPad23NewMouseControllerStateE")
    REQ(mobileAdjust, float*, "Mobile_AdjustCam")
    REQ(theCamera, char*, "TheCamera")
    REQ(accelH, float*, "_ZN7CCamera20m_fMouseAccelHorzntlE")
    REQ(accelV, float*, "_ZN7CCamera21m_fMouseAccelVerticalE")
    REQ(chairX, float*, "_ZN7CCamera22m_f3rdPersonCHairMultXE")
    REQ(chairY, float*, "_ZN7CCamera22m_f3rdPersonCHairMultYE")
    REQ(prefsLookSens, float*, "_ZN12CMenuManager22m_PrefsLookSensitivityE")
    REQ(timeStep, float*, "_ZN6CTimer12ms_fTimeStepE")
    REQ(PointerGetButton, int(*)(int,int), "_Z20LIB_PointerGetButtonii")
    REQ(PointerGetCoords, int(*)(int,int*,int*,float*), "_Z25LIB_PointerGetCoordinatesiPiS_Pf")
    REQ(ScreenW, int(*)(), "_Z17OS_ScreenGetWidthv")
    REQ(ScreenH, int(*)(), "_Z18OS_ScreenGetHeightv")
    REQ(IsMouseInverted, int(*)(), "_Z15IsMouseInvertedv")
    REQ(gTouchscreen, void**, "GTouchscreen")
    #undef REQ
    GetButtonAt = Sym<int(*)(void*,float,float)>(h, "_ZN11Touchscreen11GetButtonAtEff");
    GetHUDElementAt = Sym<int(*)(void*,float,float)>(h, "_ZN11Touchscreen15GetHUDElementAtEff");
    DbgLog("GetButtonAt=%p GetHUDElementAt=%p", (void*)GetButtonAt, (void*)GetHUDElementAt);
    GetTarget = Sym<int(*)(void*)>(h, "_ZN4CPad9GetTargetEv");
    FindPlayerPed = Sym<void*(*)()>(h, "_Z13FindPlayerPedv");
    drawFov = Sym<float*>(h, "_ZN5CDraw7ms_fFOVE");
    drawAspect = Sym<float*>(h, "_ZN5CDraw15ms_fAspectRatioE");
    frameCounter = Sym<uint32_t*>(h, "_ZN6CTimer14m_FrameCounterE");
    CWorld_LOS = Sym<bool(*)(const CVector&, const CVector&, void*, void*&, bool,bool,bool,bool,bool,bool,bool,bool)>(h, "_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb");
    void* tGetWeapon = (void*)aml->GetSym(h, "_ZN4CPad9GetWeaponEv");
    void* tCamProcess = (void*)aml->GetSym(h, "_ZN4CCam7ProcessEv");
    void* tFPWM = (void*)aml->GetSym(h, "_ZN4CCam26Process_FollowPedWithMouseERK7CVectorfff");
    void* tFind3rd = (void*)aml->GetSym(h, "_ZN7CCamera28Find3rdPersonCamTargetVectorEf7CVectorRS0_S1_");
    void* tCamControl = (void*)aml->GetSym(h, "_ZN7CCamera10CamControlEv");
    void* tPPW = (void*)aml->GetSym(h, "_ZN10CPlayerPed19ProcessPlayerWeaponEP4CPad");
    void* tCPT = (void*)aml->GetSym(h, "_Z15CanPlayerTargetv");
    void* tSNPWM = (void*)aml->GetSym(h, "_ZN7CCamera22SetNewPlayerWeaponModeEsss");
    DbgLog("symbols OK. CCam::Process=%p FPWM=%p", tCamProcess, tFPWM);
    if (!tCamProcess || !tFPWM) { LOGE("ERROR missing hook symbol"); return; }

    // ---- config
    g.Enabled = cfg->Bind("Enabled", true, "Preferences")->GetBool();
    gDebug = cfg->Bind("Debug", true, "Preferences")->GetBool();
    g.Sensitivity = cfg->Bind("Sensitivity", 1.0f, "Preferences")->GetFloat();
    g.InvertX = cfg->Bind("InvertX", false, "Preferences")->GetBool();
    g.InvertY = cfg->Bind("InvertY", false, "Preferences")->GetBool();
    g.FixAimOffset = cfg->Bind("FixAimOffset", true, "Preferences")->GetBool();
    g.RightZoneStartX = cfg->Bind("RightZoneStartX", 0.5f, "Preferences")->GetFloat();
    g.IgnoreTouchOnButtons = cfg->Bind("IgnoreTouchOnButtons", true, "Preferences")->GetBool();
    g.SwipeWhileFiring = cfg->Bind("SwipeWhileFiring", true, "Preferences")->GetBool();
    g.OnlyWhenAiming = cfg->Bind("OnlyWhenAiming", true, "Preferences")->GetBool();
    g.AimOffsetX = cfg->Bind("AimOffsetX", 0.0f, "Preferences")->GetFloat();
    g.AimOffsetY = cfg->Bind("AimOffsetY", 0.0f, "Preferences")->GetFloat();
    ParseList("NativeAimWeapons", "28,29,30", nativeAim);
    ParseList("FreeAimFirstPerson", "26,27", freeAimFirst);
    ParseList("AimButtonWeapons", "1,2,3,4,5,6,7,8,9,10,11,12,14,15,17,18,19,20,21,22,23,24,25,31,32,33", aimButton);
    g.CamEnabled  = cfg->Bind("AimCamEnabled", true, "AimCamera")->GetBool();
    g.CamOffsetX  = cfg->Bind("AimCamOffsetX", 0.60f, "AimCamera")->GetFloat();
    g.CamHeight   = cfg->Bind("AimCamHeight", 0.25f, "AimCamera")->GetFloat();
    g.CamDistance = cfg->Bind("AimCamDistance", 0.0f, "AimCamera")->GetFloat();

    bool weaponHooks = tPPW && FindPlayerPed && GetTarget && tCamControl && tSNPWM;
    if (!weaponHooks) DbgLog("weapon hooks unavailable (M4 free aim / aim-only mode off)");
    if (!weaponHooks || !tCPT) g.OnlyWhenAiming = false;
    DbgLog("config read: Enabled=%d OnlyWhenAiming=%d weaponHooks=%d CanPlayerTarget=%p", g.Enabled, g.OnlyWhenAiming, weaponHooks, tCPT);
    cfg->Save();

    aml->Hook(tCamProcess, (void*)CCam_Process_h, (void**)&CCam_Process_o);
    aml->Hook(tFPWM, (void*)FPWM_h, (void**)&FPWM_o);
    if (tGetWeapon && g.SwipeWhileFiring) aml->Hook(tGetWeapon, (void*)GetWeapon_h, (void**)&GetWeapon_o);
    else if (tGetWeapon) GetWeapon_o = (int(*)(void*))tGetWeapon;
    if (weaponHooks) {
        aml->Hook(tCamControl, (void*)CamControl_h, (void**)&CamControl_o);
        aml->Hook(tPPW, (void*)ProcessPlayerWeapon_h, (void**)&ProcessPlayerWeapon_o);
        aml->Hook(tSNPWM, (void*)SetNewPlayerWeaponMode_h, (void**)&SetNewPlayerWeaponMode_o);
        if (g.OnlyWhenAiming) aml->Hook(tCPT, (void*)CanPlayerTarget_h, (void**)&CanPlayerTarget_o);
    }
    if (tFind3rd) aml->Hook(tFind3rd, (void*)Find3rd_h, (void**)&Find3rd_o);
    else DbgLog("aim target function not found (aim fix off)");
    DbgLog("all hooks installed - loaded OK");
}
