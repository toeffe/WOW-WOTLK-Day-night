// DayForce (Luxvelum-compatible build)
//
// Same day/night force-toggle as the original DayForce, but instead of
// proxying the real SYSTEM version.dll, this build chain-loads Luxvelum's
// own version.dll (which you must rename to LuxVelum_real.dll - see
// README), forwards all 17 of its real exports to it, and adds the
// day-fraction force/hotkey logic on top. This lets Luxvelum's fog/water
// effects keep working exactly as before, with DayForce layered in.
//
// Load order: Wow.exe imports version.dll -> loads THIS DLL (renamed to
// version.dll) -> this DLL loads LuxVelum_real.dll (the renamed original
// Luxvelum loader) -> that loads the actual LuxVelum.dll payload, same as
// it always did.
//
// THIS IS UNTESTED. Same caveats as the original DayForce: verify the
// image base/timestamp check actually matches your client, back up your
// files, watch DayForce.log on first launch.

#include <windows.h>
#include <mmsystem.h>
#include <cstdint>
#include <cstdio>

#pragma comment(lib, "winmm.lib")

// ---------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------

static const uintptr_t DAY_FRACTION_ADDR = 0xD38B04; // LuxVelum "Day fraction"
static const uintptr_t TIME_MINUTES_ADDR = 0xD37F98;
static const uintptr_t TIME_HOURS_ADDR   = 0xD37F9C;
static const uintptr_t TIME_SPEED_ADDR   = 0xD37FC8; // observed 1/60
static const uintptr_t LIGHT_AMBIENT_ADDR = 0xD38BD4;
static const uintptr_t LIGHT_DIRECT_ADDR  = 0xD38BD8;
static const uintptr_t SKY_TOP_ADDR       = 0xD38BE0;
static const uintptr_t SKY_FOG_ADDR       = 0xD38BF4;
static const uintptr_t LIGHT_SUN_ADDR     = 0xD38BF8;
static const uintptr_t EXPECTED_BASE = 0x400000;
static const DWORD EXPECTED_TIMESTAMP = 0x4C2452FE;

// Midday / midnight fractions (wowdev 0..1 day cycle).
static const float DAY_VALUE   = 0.5f;
static const float NIGHT_VALUE = 0.0f;
static const int   DAY_HOURS   = 12;
static const int   NIGHT_HOURS = 0;

// Sampled live while day fraction was held at 0.5.
static const uint32_t DAY_AMBIENT   = 0xFF7A92AA;
static const uint32_t DAY_DIRECT    = 0xFFA6825E;
static const uint32_t DAY_SKY_TOP   = 0xFF2E82A2;
static const uint32_t DAY_SKY_MID   = 0xFF4A9EC0;
static const uint32_t DAY_SKY_B1    = 0xFF5AA8C8;
static const uint32_t DAY_SKY_B2    = 0xFF6AB0D0;
static const uint32_t DAY_SKY_SMOG  = 0xFF5AA0C0;
static const uint32_t DAY_SKY_FOG   = 0xFF64B6D0;
static const uint32_t DAY_SUN       = 0xFFFEF6DE;

static const uint32_t NIGHT_AMBIENT = 0xFF36586C;
static const uint32_t NIGHT_DIRECT  = 0xFF244664;
static const uint32_t NIGHT_SKY_TOP = 0xFF000A20;
static const uint32_t NIGHT_SKY_MID = 0xFF041E44;
static const uint32_t NIGHT_SKY_B1  = 0xFF04224C;
static const uint32_t NIGHT_SKY_B2  = 0xFF082E5C;
static const uint32_t NIGHT_SKY_SMOG= 0xFF10305C;
static const uint32_t NIGHT_SKY_FOG = 0xFF0A1636;
static const uint32_t NIGHT_SUN     = 0xFFF0F4FE;

static const DWORD FORCE_INTERVAL_MS = 1;

// Day-fraction object base: engine stores the float at [esi+0x40] == 0xD38B04.
static const uintptr_t DAY_OBJECT_ESI = DAY_FRACTION_ADDR - 0x40; // 0xD38AC4
static const uintptr_t SITE_DAY_STORE  = 0x4F8427;
static const uintptr_t SITE_DAY_RETURN = 0x4F842D;

// Stock DayNight light-blend (writes ambient/sky into 0xD38BD4...).
static const uintptr_t LIGHT_BLEND_FN = 0x7F3230;
static const size_t    LIGHT_BLEND_STOLEN = 9; // push ebp; mov ebp,esp; sub esp,0x14C

static const UINT HOTKEY_ID  = 0xDA11;
static const UINT HOTKEY_MOD = MOD_CONTROL | MOD_ALT;
static const UINT HOTKEY_VK  = VK_F8;

static const char* REAL_DLL_NAME = "LuxVelum_real.dll";

// ---------------------------------------------------------------------
// State
// ---------------------------------------------------------------------

enum class ForceMode : int { Off = 0, Day = 1, Night = 2 };
static volatile ForceMode g_mode = ForceMode::Off;
static float g_forcedValue = DAY_VALUE;
static int g_forcedHours = DAY_HOURS;
static bool g_imageVerified = false;
static HMODULE g_realDll = nullptr;

static bool g_dayHookInstalled = false;
static uint8_t g_dayHookOriginal[6] = {};
static bool g_lightBlendHooked = false;
static uint8_t g_lightBlendOriginal[16] = {};
static void* g_lightBlendTrampoline = nullptr;
static bool g_haveSavedClock = false;
static float g_savedTimeSpeed = 0.016666669f;
static int g_savedHours = 0;
static int g_savedMinutes = 0;

static void LogLine(const char* msg) {
    FILE* f = nullptr;
    fopen_s(&f, "DayForce.log", "a");
    if (f) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(f, "[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, msg);
        fclose(f);
    }
}

// ---------------------------------------------------------------------
// Image verification
// ---------------------------------------------------------------------

static bool VerifyImage() {
    HMODULE hMod = GetModuleHandleA(nullptr);
    uintptr_t base = reinterpret_cast<uintptr_t>(hMod);

    if (base != EXPECTED_BASE) {
        char buf[256];
        sprintf_s(buf, "Image base mismatch: got 0x%zX, expected 0x%zX. Refusing to patch.",
                   base, EXPECTED_BASE);
        LogLine(buf);
        return false;
    }

    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(hMod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        LogLine("Not a valid PE image. Refusing to patch.");
        return false;
    }
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(
        reinterpret_cast<uint8_t*>(hMod) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        LogLine("Bad NT signature. Refusing to patch.");
        return false;
    }

    DWORD timestamp = nt->FileHeader.TimeDateStamp;
    if (timestamp != EXPECTED_TIMESTAMP) {
        char buf[256];
        sprintf_s(buf, "PE timestamp mismatch: got 0x%08X, expected 0x%08X. Refusing to patch.",
                   timestamp, EXPECTED_TIMESTAMP);
        LogLine(buf);
        return false;
    }

    LogLine("Image verified OK (base + timestamp match build 12340). Patch target considered valid.");
    return true;
}

static bool SanityCheckCurrentValue() {
    float* ptr = reinterpret_cast<float*>(DAY_FRACTION_ADDR);
    __try {
        float v = *ptr;
        if (!(v == v)) {
            LogLine("Sanity check failed: current value is NaN. Refusing to patch.");
            return false;
        }
        if (v < -2.0f || v > 2.0f) {
            char buf[128];
            sprintf_s(buf, "Sanity check failed: current value %.4f out of expected range. Refusing to patch.", v);
            LogLine(buf);
            return false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("Sanity check failed: address unreadable (access violation). Refusing to patch.");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------
// Force writer + day-store hook + light-blend pre-hook
// ---------------------------------------------------------------------
// Strobing fixed by owning light-blend timing. Hardcoded palettes looked
// wrong (not real midday). New approach: freeze day-fraction + clock to
// 12:00 / 00:00, clear storm, then RUN stock light-blend so the client
// builds the real sky/lights from Light.dbc for that time.

static const uintptr_t STORM_WEIGHT_ADDR = 0xD38B88;
static const uintptr_t LIGHT_PARAM_SLOT_ADDR = 0xD38B58; // -1 = none

static void SaveClockIfNeeded() {
    if (g_haveSavedClock)
        return;
    __try {
        g_savedTimeSpeed = *reinterpret_cast<float*>(TIME_SPEED_ADDR);
        g_savedHours = *reinterpret_cast<int*>(TIME_HOURS_ADDR);
        g_savedMinutes = *reinterpret_cast<int*>(TIME_MINUTES_ADDR);
        g_haveSavedClock = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static void RestoreClock() {
    if (!g_haveSavedClock)
        return;
    __try {
        *reinterpret_cast<float*>(TIME_SPEED_ADDR) = g_savedTimeSpeed;
        *reinterpret_cast<int*>(TIME_HOURS_ADDR) = g_savedHours;
        *reinterpret_cast<int*>(TIME_MINUTES_ADDR) = g_savedMinutes;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Time inputs only — colors come from stock light-blend.
static void ApplyForcedTime() {
    if (g_mode == ForceMode::Off)
        return;
    __try {
        *reinterpret_cast<float*>(DAY_FRACTION_ADDR) = g_forcedValue;
        *reinterpret_cast<int*>(TIME_HOURS_ADDR) = g_forcedHours;
        *reinterpret_cast<int*>(TIME_MINUTES_ADDR) = 0;
        *reinterpret_cast<float*>(TIME_SPEED_ADDR) = 0.0f;
        // Clear sky: no storm blend, no screen-effect light slot.
        *reinterpret_cast<float*>(STORM_WEIGHT_ADDR) = 0.0f;
        *reinterpret_cast<int*>(LIGHT_PARAM_SLOT_ADDR) = -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static void __cdecl ApplyForcedTime_Cdecl() {
    if (g_mode != ForceMode::Off && g_imageVerified)
        ApplyForcedTime();
}

static DWORD WINAPI WriterThread(LPVOID) {
    timeBeginPeriod(1);
    for (;;) {
        if (g_mode != ForceMode::Off && g_imageVerified)
            ApplyForcedTime();
        Sleep(FORCE_INTERVAL_MS);
    }
    return 0;
}

// ---- Safe day-fraction store hook (only when esi is the day object) ----

static void __declspec(naked) DayStoreTrampoline() {
    __asm {
        cmp dword ptr [g_mode], 0
        je do_original
        cmp esi, DAY_OBJECT_ESI
        jne do_original
        mov eax, dword ptr [g_forcedValue]
        mov dword ptr [esi + 0x40], eax
        jmp go_back
    do_original:
        fld dword ptr [eax + 0x3c]
        fstp dword ptr [esi + 0x40]
    go_back:
        push SITE_DAY_RETURN
        ret
    }
}

static bool InstallDayStoreHook() {
    auto* site = reinterpret_cast<uint8_t*>(SITE_DAY_STORE);
    static const uint8_t kExpected[6] = { 0xD9, 0x40, 0x3C, 0xD9, 0x5E, 0x40 };
    __try {
        for (int i = 0; i < 6; ++i) {
            if (site[i] != kExpected[i]) {
                char buf[160];
                sprintf_s(buf, "Day-store site mismatch (got %02X expected %02X). Skipping day hook.",
                          site[i], kExpected[i]);
                LogLine(buf);
                return false;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("Day-store site unreadable.");
        return false;
    }

    DWORD oldProt = 0;
    if (!VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &oldProt))
        return false;
    for (int i = 0; i < 6; ++i)
        g_dayHookOriginal[i] = site[i];
    const uintptr_t rel = reinterpret_cast<uintptr_t>(&DayStoreTrampoline) - (SITE_DAY_STORE + 5);
    site[0] = 0xE9;
    site[1] = static_cast<uint8_t>(rel);
    site[2] = static_cast<uint8_t>(rel >> 8);
    site[3] = static_cast<uint8_t>(rel >> 16);
    site[4] = static_cast<uint8_t>(rel >> 24);
    site[5] = 0x90;
    FlushInstructionCache(GetCurrentProcess(), site, 6);
    VirtualProtect(site, 6, oldProt, &oldProt);
    g_dayHookInstalled = true;
    LogLine("Safe day-fraction store hook installed (esi==day-object only).");
    return true;
}

static void RemoveDayStoreHook() {
    if (!g_dayHookInstalled)
        return;
    auto* site = reinterpret_cast<uint8_t*>(SITE_DAY_STORE);
    DWORD oldProt = 0;
    if (VirtualProtect(site, 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
        for (int i = 0; i < 6; ++i)
            site[i] = g_dayHookOriginal[i];
        FlushInstructionCache(GetCurrentProcess(), site, 6);
        VirtualProtect(site, 6, oldProt, &oldProt);
    }
    g_dayHookInstalled = false;
}

// ---- Post-hook DayNight light-blend (0x7F3230) ----

// Always run stock light-blend, but when forcing push 12:00/00:00 (+ clear
// storm) first so the blend builds a real midday/midnight sky from DBC data.
static void __declspec(naked) LightBlendDetour() {
    __asm {
        pushad
        pushfd
        call ApplyForcedTime_Cdecl
        popfd
        popad
        call dword ptr [g_lightBlendTrampoline]
        ret
    }
}

static bool InstallLightBlendHook() {
    auto* site = reinterpret_cast<uint8_t*>(LIGHT_BLEND_FN);
    // Expected prologue: 55 8B EC 81 EC 4C 01 00 00
    static const uint8_t kExpected[9] = {
        0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x4C, 0x01, 0x00, 0x00
    };
    __try {
        for (size_t i = 0; i < LIGHT_BLEND_STOLEN; ++i) {
            if (site[i] != kExpected[i]) {
                char buf[160];
                sprintf_s(buf, "Light-blend prologue mismatch at +%zu (got %02X). Hook skipped.",
                          i, site[i]);
                LogLine(buf);
                return false;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("Light-blend site unreadable.");
        return false;
    }

    // Trampoline: stolen bytes + jmp back to site+9
    g_lightBlendTrampoline = VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_lightBlendTrampoline) {
        LogLine("VirtualAlloc failed for light-blend trampoline.");
        return false;
    }
    auto* tri = reinterpret_cast<uint8_t*>(g_lightBlendTrampoline);
    for (size_t i = 0; i < LIGHT_BLEND_STOLEN; ++i)
        tri[i] = site[i];
    const uintptr_t cont = LIGHT_BLEND_FN + LIGHT_BLEND_STOLEN;
    tri[LIGHT_BLEND_STOLEN] = 0xE9;
    const uintptr_t relBack = cont - (reinterpret_cast<uintptr_t>(tri) + LIGHT_BLEND_STOLEN + 5);
    tri[LIGHT_BLEND_STOLEN + 1] = static_cast<uint8_t>(relBack);
    tri[LIGHT_BLEND_STOLEN + 2] = static_cast<uint8_t>(relBack >> 8);
    tri[LIGHT_BLEND_STOLEN + 3] = static_cast<uint8_t>(relBack >> 16);
    tri[LIGHT_BLEND_STOLEN + 4] = static_cast<uint8_t>(relBack >> 24);

    DWORD oldProt = 0;
    if (!VirtualProtect(site, LIGHT_BLEND_STOLEN, PAGE_EXECUTE_READWRITE, &oldProt))
        return false;
    for (size_t i = 0; i < LIGHT_BLEND_STOLEN; ++i)
        g_lightBlendOriginal[i] = site[i];

    const uintptr_t rel = reinterpret_cast<uintptr_t>(&LightBlendDetour) - (LIGHT_BLEND_FN + 5);
    site[0] = 0xE9;
    site[1] = static_cast<uint8_t>(rel);
    site[2] = static_cast<uint8_t>(rel >> 8);
    site[3] = static_cast<uint8_t>(rel >> 16);
    site[4] = static_cast<uint8_t>(rel >> 24);
    for (size_t i = 5; i < LIGHT_BLEND_STOLEN; ++i)
        site[i] = 0x90;

    FlushInstructionCache(GetCurrentProcess(), site, LIGHT_BLEND_STOLEN);
    VirtualProtect(site, LIGHT_BLEND_STOLEN, oldProt, &oldProt);
    g_lightBlendHooked = true;
    LogLine("DayNight light-blend hooked at 0x7F3230 (pre-set time, then stock blend).");
    return true;
}

static void RemoveLightBlendHook() {
    if (!g_lightBlendHooked)
        return;
    auto* site = reinterpret_cast<uint8_t*>(LIGHT_BLEND_FN);
    DWORD oldProt = 0;
    if (VirtualProtect(site, LIGHT_BLEND_STOLEN, PAGE_EXECUTE_READWRITE, &oldProt)) {
        for (size_t i = 0; i < LIGHT_BLEND_STOLEN; ++i)
            site[i] = g_lightBlendOriginal[i];
        FlushInstructionCache(GetCurrentProcess(), site, LIGHT_BLEND_STOLEN);
        VirtualProtect(site, LIGHT_BLEND_STOLEN, oldProt, &oldProt);
    }
    if (g_lightBlendTrampoline) {
        VirtualFree(g_lightBlendTrampoline, 0, MEM_RELEASE);
        g_lightBlendTrampoline = nullptr;
    }
    g_lightBlendHooked = false;
}

// ---------------------------------------------------------------------
// Hotkey listener thread
// ---------------------------------------------------------------------

static void ApplyModeChange(ForceMode newMode) {
    if (newMode == ForceMode::Off) {
        g_mode = ForceMode::Off;
        RestoreClock();
        LogLine("Mode -> OFF (real server time restored).");
        return;
    }

    SaveClockIfNeeded();
    g_forcedValue = (newMode == ForceMode::Day) ? DAY_VALUE : NIGHT_VALUE;
    g_forcedHours = (newMode == ForceMode::Day) ? DAY_HOURS : NIGHT_HOURS;
    g_mode = newMode;
    ApplyForcedTime();
    LogLine(newMode == ForceMode::Day ? "Mode -> FORCE DAY (12:00, stock sky)." : "Mode -> FORCE NIGHT (00:00, stock sky).");
}

static DWORD WINAPI HotkeyThread(LPVOID) {
    g_imageVerified = VerifyImage() && SanityCheckCurrentValue();
    if (!g_imageVerified) {
        LogLine("DayForce will NOT activate for this process (verification failed).");
        return 0;
    }

    InstallDayStoreHook();
    InstallLightBlendHook();
    LogLine("DayForce armed (freeze time + stock light-blend). Ctrl+Alt+F8 cycles OFF -> DAY -> NIGHT -> OFF.");

    if (!RegisterHotKey(nullptr, HOTKEY_ID, HOTKEY_MOD, HOTKEY_VK)) {
        LogLine("RegisterHotKey failed.");
        return 0;
    }

    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        if (msg.message == WM_HOTKEY && msg.wParam == HOTKEY_ID) {
            ForceMode next;
            switch (g_mode) {
                case ForceMode::Off:   next = ForceMode::Day;   break;
                case ForceMode::Day:   next = ForceMode::Night; break;
                default:               next = ForceMode::Off;   break;
            }
            ApplyModeChange(next);
        }
    }
    UnregisterHotKey(nullptr, HOTKEY_ID);
    return 0;
}

// ---------------------------------------------------------------------
// version.dll export forwarding -> chain-loaded LuxVelum_real.dll
// ---------------------------------------------------------------------
// All 17 exports Luxvelum's own version.dll provides, forwarded through
// function pointers resolved from LuxVelum_real.dll at load time.

typedef DWORD(WINAPI* GetFileVersionInfoSizeA_t)(LPCSTR, LPDWORD);
typedef BOOL(WINAPI* GetFileVersionInfoA_t)(LPCSTR, DWORD, DWORD, LPVOID);
typedef BOOL(WINAPI* GetFileVersionInfoByHandle_t)(HANDLE, DWORD, DWORD, LPVOID);
typedef DWORD(WINAPI* GetFileVersionInfoExA_t)(DWORD, LPCSTR, DWORD, DWORD, LPVOID);
typedef DWORD(WINAPI* GetFileVersionInfoExW_t)(DWORD, LPCWSTR, DWORD, DWORD, LPVOID);
typedef DWORD(WINAPI* GetFileVersionInfoSizeExA_t)(DWORD, LPCSTR, LPDWORD);
typedef DWORD(WINAPI* GetFileVersionInfoSizeExW_t)(DWORD, LPCWSTR, LPDWORD);
typedef DWORD(WINAPI* GetFileVersionInfoSizeW_t)(LPCWSTR, LPDWORD);
typedef BOOL(WINAPI* GetFileVersionInfoW_t)(LPCWSTR, DWORD, DWORD, LPVOID);
typedef DWORD(WINAPI* VerFindFileA_t)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
typedef DWORD(WINAPI* VerFindFileW_t)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
typedef DWORD(WINAPI* VerInstallFileA_t)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT);
typedef DWORD(WINAPI* VerInstallFileW_t)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT);
typedef DWORD(WINAPI* VerLanguageNameA_t)(DWORD, LPSTR, DWORD);
typedef DWORD(WINAPI* VerLanguageNameW_t)(DWORD, LPWSTR, DWORD);
typedef BOOL(WINAPI* VerQueryValueA_t)(LPCVOID, LPCSTR, LPVOID*, PUINT);
typedef BOOL(WINAPI* VerQueryValueW_t)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

static GetFileVersionInfoSizeA_t     R_GetFileVersionInfoSizeA = nullptr;
static GetFileVersionInfoA_t         R_GetFileVersionInfoA = nullptr;
static GetFileVersionInfoByHandle_t  R_GetFileVersionInfoByHandle = nullptr;
static GetFileVersionInfoExA_t       R_GetFileVersionInfoExA = nullptr;
static GetFileVersionInfoExW_t       R_GetFileVersionInfoExW = nullptr;
static GetFileVersionInfoSizeExA_t   R_GetFileVersionInfoSizeExA = nullptr;
static GetFileVersionInfoSizeExW_t   R_GetFileVersionInfoSizeExW = nullptr;
static GetFileVersionInfoSizeW_t     R_GetFileVersionInfoSizeW = nullptr;
static GetFileVersionInfoW_t         R_GetFileVersionInfoW = nullptr;
static VerFindFileA_t                R_VerFindFileA = nullptr;
static VerFindFileW_t                R_VerFindFileW = nullptr;
static VerInstallFileA_t             R_VerInstallFileA = nullptr;
static VerInstallFileW_t             R_VerInstallFileW = nullptr;
static VerLanguageNameA_t            R_VerLanguageNameA = nullptr;
static VerLanguageNameW_t            R_VerLanguageNameW = nullptr;
static VerQueryValueA_t              R_VerQueryValueA = nullptr;
static VerQueryValueW_t              R_VerQueryValueW = nullptr;

template <typename T>
static T Resolve(HMODULE mod, const char* name) {
    T fn = reinterpret_cast<T>(GetProcAddress(mod, name));
    if (!fn) {
        char buf[160];
        sprintf_s(buf, "WARNING: could not resolve export '%s' from %s", name, REAL_DLL_NAME);
        LogLine(buf);
    }
    return fn;
}

static void LoadRealDll() {
    g_realDll = LoadLibraryA(REAL_DLL_NAME);
    if (!g_realDll) {
        char buf[256];
        sprintf_s(buf,
            "FATAL: could not load %s (expected renamed Luxvelum loader next to this DLL). "
            "Did you rename the original version.dll to %s per the README? Game will likely fail to start or Luxvelum will not load.",
            REAL_DLL_NAME, REAL_DLL_NAME);
        LogLine(buf);
        return;
    }
    LogLine("Loaded LuxVelum_real.dll successfully, resolving exports...");

    R_GetFileVersionInfoSizeA    = Resolve<GetFileVersionInfoSizeA_t>(g_realDll, "GetFileVersionInfoSizeA");
    R_GetFileVersionInfoA        = Resolve<GetFileVersionInfoA_t>(g_realDll, "GetFileVersionInfoA");
    R_GetFileVersionInfoByHandle = Resolve<GetFileVersionInfoByHandle_t>(g_realDll, "GetFileVersionInfoByHandle");
    R_GetFileVersionInfoExA      = Resolve<GetFileVersionInfoExA_t>(g_realDll, "GetFileVersionInfoExA");
    R_GetFileVersionInfoExW      = Resolve<GetFileVersionInfoExW_t>(g_realDll, "GetFileVersionInfoExW");
    R_GetFileVersionInfoSizeExA  = Resolve<GetFileVersionInfoSizeExA_t>(g_realDll, "GetFileVersionInfoSizeExA");
    R_GetFileVersionInfoSizeExW  = Resolve<GetFileVersionInfoSizeExW_t>(g_realDll, "GetFileVersionInfoSizeExW");
    R_GetFileVersionInfoSizeW    = Resolve<GetFileVersionInfoSizeW_t>(g_realDll, "GetFileVersionInfoSizeW");
    R_GetFileVersionInfoW        = Resolve<GetFileVersionInfoW_t>(g_realDll, "GetFileVersionInfoW");
    R_VerFindFileA               = Resolve<VerFindFileA_t>(g_realDll, "VerFindFileA");
    R_VerFindFileW               = Resolve<VerFindFileW_t>(g_realDll, "VerFindFileW");
    R_VerInstallFileA            = Resolve<VerInstallFileA_t>(g_realDll, "VerInstallFileA");
    R_VerInstallFileW            = Resolve<VerInstallFileW_t>(g_realDll, "VerInstallFileW");
    R_VerLanguageNameA           = Resolve<VerLanguageNameA_t>(g_realDll, "VerLanguageNameA");
    R_VerLanguageNameW           = Resolve<VerLanguageNameW_t>(g_realDll, "VerLanguageNameW");
    R_VerQueryValueA             = Resolve<VerQueryValueA_t>(g_realDll, "VerQueryValueA");
    R_VerQueryValueW             = Resolve<VerQueryValueW_t>(g_realDll, "VerQueryValueW");

    LogLine("Export resolution complete.");
}

extern "C" {

__declspec(dllexport) DWORD WINAPI GetFileVersionInfoSizeA_Proxy(LPCSTR a, LPDWORD b) {
    return R_GetFileVersionInfoSizeA ? R_GetFileVersionInfoSizeA(a, b) : 0;
}
__declspec(dllexport) BOOL WINAPI GetFileVersionInfoA_Proxy(LPCSTR a, DWORD b, DWORD c, LPVOID d) {
    return R_GetFileVersionInfoA ? R_GetFileVersionInfoA(a, b, c, d) : FALSE;
}
__declspec(dllexport) BOOL WINAPI GetFileVersionInfoByHandle_Proxy(HANDLE a, DWORD b, DWORD c, LPVOID d) {
    return R_GetFileVersionInfoByHandle ? R_GetFileVersionInfoByHandle(a, b, c, d) : FALSE;
}
__declspec(dllexport) DWORD WINAPI GetFileVersionInfoExA_Proxy(DWORD a, LPCSTR b, DWORD c, DWORD d, LPVOID e) {
    return R_GetFileVersionInfoExA ? R_GetFileVersionInfoExA(a, b, c, d, e) : 0;
}
__declspec(dllexport) DWORD WINAPI GetFileVersionInfoExW_Proxy(DWORD a, LPCWSTR b, DWORD c, DWORD d, LPVOID e) {
    return R_GetFileVersionInfoExW ? R_GetFileVersionInfoExW(a, b, c, d, e) : 0;
}
__declspec(dllexport) DWORD WINAPI GetFileVersionInfoSizeExA_Proxy(DWORD a, LPCSTR b, LPDWORD c) {
    return R_GetFileVersionInfoSizeExA ? R_GetFileVersionInfoSizeExA(a, b, c) : 0;
}
__declspec(dllexport) DWORD WINAPI GetFileVersionInfoSizeExW_Proxy(DWORD a, LPCWSTR b, LPDWORD c) {
    return R_GetFileVersionInfoSizeExW ? R_GetFileVersionInfoSizeExW(a, b, c) : 0;
}
__declspec(dllexport) DWORD WINAPI GetFileVersionInfoSizeW_Proxy(LPCWSTR a, LPDWORD b) {
    return R_GetFileVersionInfoSizeW ? R_GetFileVersionInfoSizeW(a, b) : 0;
}
__declspec(dllexport) BOOL WINAPI GetFileVersionInfoW_Proxy(LPCWSTR a, DWORD b, DWORD c, LPVOID d) {
    return R_GetFileVersionInfoW ? R_GetFileVersionInfoW(a, b, c, d) : FALSE;
}
__declspec(dllexport) DWORD WINAPI VerFindFileA_Proxy(DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPSTR e, PUINT f, LPSTR g, PUINT h) {
    return R_VerFindFileA ? R_VerFindFileA(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI VerFindFileW_Proxy(DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPWSTR e, PUINT f, LPWSTR g, PUINT h) {
    return R_VerFindFileW ? R_VerFindFileW(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI VerInstallFileA_Proxy(DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPCSTR e, LPCSTR f, LPSTR g, PUINT h) {
    return R_VerInstallFileA ? R_VerInstallFileA(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI VerInstallFileW_Proxy(DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPCWSTR e, LPCWSTR f, LPWSTR g, PUINT h) {
    return R_VerInstallFileW ? R_VerInstallFileW(a, b, c, d, e, f, g, h) : 0;
}
__declspec(dllexport) DWORD WINAPI VerLanguageNameA_Proxy(DWORD a, LPSTR b, DWORD c) {
    return R_VerLanguageNameA ? R_VerLanguageNameA(a, b, c) : 0;
}
__declspec(dllexport) DWORD WINAPI VerLanguageNameW_Proxy(DWORD a, LPWSTR b, DWORD c) {
    return R_VerLanguageNameW ? R_VerLanguageNameW(a, b, c) : 0;
}
__declspec(dllexport) BOOL WINAPI VerQueryValueA_Proxy(LPCVOID a, LPCSTR b, LPVOID* c, PUINT d) {
    return R_VerQueryValueA ? R_VerQueryValueA(a, b, c, d) : FALSE;
}
__declspec(dllexport) BOOL WINAPI VerQueryValueW_Proxy(LPCVOID a, LPCWSTR b, LPVOID* c, PUINT d) {
    return R_VerQueryValueW ? R_VerQueryValueW(a, b, c, d) : FALSE;
}

} // extern "C"

// ---------------------------------------------------------------------
// DllMain
// ---------------------------------------------------------------------

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hModule);
            LogLine("=== DayForce (Luxvelum-compatible) loaded ===");
            LoadRealDll();
            CreateThread(nullptr, 0, HotkeyThread, nullptr, 0, nullptr);
            CreateThread(nullptr, 0, WriterThread, nullptr, 0, nullptr);
            break;
        case DLL_PROCESS_DETACH:
            RemoveLightBlendHook();
            RemoveDayStoreHook();
            if (g_realDll) FreeLibrary(g_realDll);
            break;
    }
    return TRUE;
}
