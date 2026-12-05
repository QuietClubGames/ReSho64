// Host controls: keyboard keys and game controllers (through SDL2 when SDL2.dll is next to the exe, else
// XInput and DirectInput) -> the arcade's per-player controls, with remappable bindings saved to controls.ini
// next to the exe.
//
// Controller handling adapted from ReLayer (port/pc/pad_map.c, pad_xinput.c), Copyright (c) 2026 The ReLayer
// project, MIT License (see LICENSE-ReLayer.txt in this folder). Changes (from ReBuriki, then for Samurai
// Shodown 64): four buttons, a keyboard binding next to each controller binding, one mapping per player,
// several controller buttons per control, a switch for each stick, and ready-made controller schemes.
#include "fe_internal.h"
#include "frontend.h"
#include "../hw.h"
#include "../product.h"
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <algorithm>
#include <string>
#include <type_traits>
#include <vector>
#define DIRECTINPUT_VERSION 0x0800
#include <initguid.h>
#include <dinput.h>

// ---------------------------------------------------------------- controllers
// What a controller is doing this frame. Xbox-style controllers (XInput) fill buttons (XINPUT_GAMEPAD bits),
// the triggers and the sticks. Other controllers (DirectInput) fill jb (buttons 1-32), their hat switch as
// the D-pad bits of buttons, and their X/Y axes as the left stick (many retro pads send the D-pad that way).
struct PadRaw { int connected; uint16_t buttons; uint32_t jb; uint8_t lt, rt; int16_t lx, ly, rx, ry; };

// ---- XInput
struct XPad { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; };
struct XState { DWORD dwPacketNumber; XPad Gamepad; };
typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XState*);

static XInputGetStateFn g_get;
static PadRaw g_slot[4];
static int g_retry[4];          // frames until we look at an empty slot again (polling those is slow)
static bool g_pad_tried;

static const uint16_t k_xbits[SRC_J1] = {
    0, 0x0001, 0x0002, 0x0004, 0x0008,    // none, d-pad up down left right
    0x0010, 0x0020, 0x0040, 0x0080,       // start, back, ls, rs
    0x0100, 0x0200, 0x1000, 0x2000, 0x4000, 0x8000,   // lb rb a b x y
    0, 0,                                 // lt rt (analogue)
};

static const struct { const char* name; int src; } k_pad_names[] = {
    {"none", SRC_NONE}, {"dup", SRC_DUP}, {"ddown", SRC_DDOWN}, {"dleft", SRC_DLEFT}, {"dright", SRC_DRIGHT},
    {"start", SRC_START}, {"back", SRC_BACK}, {"view", SRC_BACK}, {"menu", SRC_START},
    {"ls", SRC_LS}, {"rs", SRC_RS}, {"lb", SRC_LB}, {"rb", SRC_RB},
    {"a", SRC_A}, {"b", SRC_B}, {"x", SRC_X}, {"y", SRC_Y}, {"lt", SRC_LT}, {"rt", SRC_RT},
};   // and btn1 ... btn32 for the buttons of other controllers

// ---- DirectInput: every other game controller (USB pads and adapters, arcade sticks in DirectInput mode).
// Windows' own dinput8.dll, loaded when the game starts. Looking for controllers can take a while on some
// PCs (a slow driver), so a thread of its own does that, at the start and whenever Windows says a device
// came or went; the game's thread only reads the controllers that were found.
// Such a controller takes part (becomes a player's, is seen by the menu) from its first button or hat
// press: some devices that aren't controllers at all say they are (a wireless keyboard's receiver can show
// up as a 16-button gamepad), and those must not take player 1's place.
struct JoyState { LONG ax[8]; DWORD pov[4]; BYTE btn[32]; };     // our own data format (like DIJOYSTATE)
struct DiPad {
    IDirectInputDevice8A* dev;
    GUID guid;
    char name[48];
    int right;           // which axes are the right stick: 0 none, 1 Z / Rz, 2 Rx / Ry
    int retry;           // frames until we try a controller that stopped answering again
    unsigned joined;     // 0 until a button or the hat is pressed; then the order of those first presses
    PadRaw st;
};
typedef HRESULT(WINAPI* DI8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

static IDirectInput8A* g_di;
static DIOBJECTDATAFORMAT g_di_objs[8 + 4 + 32];
static DIDATAFORMAT g_di_fmt;
static std::vector<DiPad> g_dpads;        // the game thread's
static HANDLE g_scan_wake;                // auto-reset: look for controllers again
// handed over between the threads, under g_scan_lock
static SRWLOCK g_scan_lock = SRWLOCK_INIT;
static std::vector<GUID> g_scan_open;     // the controllers the game thread has open
static std::vector<DiPad> g_scan_new;     // controllers the scan opened, not taken yet
static std::vector<GUID> g_scan_attached; // every game controller attached at the last scan
static bool g_scan_done;

static bool has_guid(const std::vector<GUID>& v, const GUID& g) {
    for (auto& x : v) if (IsEqualGUID(x, g)) return true;
    return false;
}

static void di_format_init(void) {
    static const GUID* axes[8] = {&GUID_XAxis, &GUID_YAxis, &GUID_ZAxis, &GUID_RxAxis, &GUID_RyAxis, &GUID_RzAxis,
                                  &GUID_Slider, &GUID_Slider};
    DWORD n = 0;
    for (int i = 0; i < 8; i++)
        g_di_objs[n++] = {axes[i], (DWORD)(offsetof(JoyState, ax) + i * sizeof(LONG)),
                          DIDFT_AXIS | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, DIDOI_ASPECTPOSITION};
    for (int i = 0; i < 4; i++)
        g_di_objs[n++] = {&GUID_POV, (DWORD)(offsetof(JoyState, pov) + i * sizeof(DWORD)),
                          DIDFT_POV | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, 0};
    for (int i = 0; i < 32; i++)
        g_di_objs[n++] = {nullptr, (DWORD)(offsetof(JoyState, btn) + i), DIDFT_BUTTON | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL, 0};
    g_di_fmt = {sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, sizeof(JoyState), n, g_di_objs};
}

// Each axis reads -32767 ... 32767 (as XInput's sticks), with no dead zone of DirectInput's own.
struct AxisSeen { bool z, rz, rx, ry; IDirectInputDevice8A* dev; };
static BOOL CALLBACK di_axis_cb(LPCDIDEVICEOBJECTINSTANCEA o, LPVOID ctx) {
    AxisSeen* a = (AxisSeen*)ctx;
    DIPROPRANGE r = {};
    r.diph = {sizeof r, sizeof(DIPROPHEADER), o->dwType, DIPH_BYID};
    r.lMin = -32767;
    r.lMax = 32767;
    a->dev->SetProperty(DIPROP_RANGE, &r.diph);
    DIPROPDWORD dz = {};
    dz.diph = {sizeof dz, sizeof(DIPROPHEADER), o->dwType, DIPH_BYID};
    a->dev->SetProperty(DIPROP_DEADZONE, &dz.diph);
    if (IsEqualGUID(o->guidType, GUID_ZAxis)) a->z = true;
    if (IsEqualGUID(o->guidType, GUID_RzAxis)) a->rz = true;
    if (IsEqualGUID(o->guidType, GUID_RxAxis)) a->rx = true;
    if (IsEqualGUID(o->guidType, GUID_RyAxis)) a->ry = true;
    return DIENUM_CONTINUE;
}

// An Xbox-style controller is also a DirectInput device; XInput already reads it, so it is left out here
// (else it would count twice). Windows marks those with "IG_" in the device's path.
static bool di_is_xinput(IDirectInputDevice8A* dev, const char* name, DWORD vidpid) {
    DIPROPGUIDANDPATH gp = {};
    gp.diph = {sizeof gp, sizeof(DIPROPHEADER), 0, DIPH_DEVICE};
    if (SUCCEEDED(dev->GetProperty(DIPROP_GUIDANDPATH, &gp.diph))) {
        for (const wchar_t* p = gp.wszPath; *p; p++)
            if ((p[0] == L'I' || p[0] == L'i') && (p[1] == L'G' || p[1] == L'g') && p[2] == L'_') return true;
    }
    // a Microsoft Xbox controller that doesn't show it in the path
    return LOWORD(vidpid) == 0x045E && strstr(name, "Xbox");
}

// 1 opened, 0 not one of ours (an Xbox controller), -1 couldn't open it now (tried again at the next scan)
static int di_open(const DIDEVICEINSTANCEA& inst, DiPad* out) {
    IDirectInputDevice8A* dev = nullptr;
    if (FAILED(g_di->CreateDevice(inst.guidInstance, &dev, nullptr)) || !dev) return -1;
    DIPROPDWORD vp = {};
    vp.diph = {sizeof vp, sizeof(DIPROPHEADER), 0, DIPH_DEVICE};
    dev->GetProperty(DIPROP_VIDPID, &vp.diph);
    if (di_is_xinput(dev, inst.tszProductName, vp.dwData)) {
        fe_log("[input] %s (%04X:%04X) is read through XInput", inst.tszProductName,
               (unsigned)LOWORD(vp.dwData), (unsigned)HIWORD(vp.dwData));
        dev->Release();
        return 0;
    }
    // no SetCooperativeLevel: DirectInput's default, background and non-exclusive, is what we want (as XInput)
    if (FAILED(dev->SetDataFormat(&g_di_fmt))) { dev->Release(); return -1; }
    AxisSeen seen = {};
    seen.dev = dev;
    dev->EnumObjects(di_axis_cb, &seen, DIDFT_AXIS);
    dev->Acquire();
    *out = {};
    out->dev = dev;
    out->guid = inst.guidInstance;
    snprintf(out->name, sizeof out->name, "%s", inst.tszProductName[0] ? inst.tszProductName : "Game controller");
    out->right = seen.z && seen.rz ? 1 : seen.rx && seen.ry ? 2 : 0;
    DIDEVCAPS caps = {};
    caps.dwSize = sizeof caps;
    dev->GetCapabilities(&caps);
    fe_log("[input] DirectInput controller: %s (%04X:%04X), %u buttons, %u axes, %u hats", out->name,
           (unsigned)LOWORD(vp.dwData), (unsigned)HIWORD(vp.dwData), (unsigned)caps.dwButtons,
           (unsigned)caps.dwAxes, (unsigned)caps.dwPOVs);
    return 1;
}

static BOOL CALLBACK di_enum_cb(LPCDIDEVICEINSTANCEA inst, LPVOID ctx) {
    ((std::vector<DIDEVICEINSTANCEA>*)ctx)->push_back(*inst);
    return DIENUM_CONTINUE;
}

static DWORD WINAPI di_scan_thread(void*) {
    std::vector<GUID> xinput;              // Xbox controllers seen, left to XInput
    for (;;) {
        WaitForSingleObject(g_scan_wake, INFINITE);
        Sleep(300);                        // a device just plugged in: let Windows finish setting it up
        std::vector<DIDEVICEINSTANCEA> list;
        g_di->EnumDevices(DI8DEVCLASS_GAMECTRL, di_enum_cb, &list, DIEDFL_ATTACHEDONLY);
        std::vector<GUID> have;
        AcquireSRWLockExclusive(&g_scan_lock);
        have = g_scan_open;
        for (auto& p : g_scan_new) have.push_back(p.guid);
        ReleaseSRWLockExclusive(&g_scan_lock);
        std::vector<DiPad> opened;
        std::vector<GUID> attached;
        for (auto& inst : list) {
            attached.push_back(inst.guidInstance);
            if (has_guid(have, inst.guidInstance) || has_guid(xinput, inst.guidInstance)) continue;
            DiPad p;
            const int r = di_open(inst, &p);
            if (r > 0) opened.push_back(p);
            else if (r == 0) xinput.push_back(inst.guidInstance);
        }
        AcquireSRWLockExclusive(&g_scan_lock);
        g_scan_new.insert(g_scan_new.end(), opened.begin(), opened.end());
        g_scan_attached = attached;
        g_scan_done = true;
        ReleaseSRWLockExclusive(&g_scan_lock);
    }
}

static void di_init(void) {
    if (getenv("SAMS64_NO_DINPUT")) { fe_log("[input] DirectInput switched off (SAMS64_NO_DINPUT)"); return; }
    HMODULE h = LoadLibraryA("dinput8.dll");
    DI8CreateFn create = h ? (DI8CreateFn)(void*)GetProcAddress(h, "DirectInput8Create") : nullptr;
    if (!create || FAILED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8A, (void**)&g_di, nullptr)) || !g_di) {
        g_di = nullptr;
        fe_log("[input] no DirectInput; only Xbox-style controllers");
        return;
    }
    di_format_init();
    g_scan_wake = CreateEventA(nullptr, FALSE, TRUE, nullptr);      // signalled: the first scan straight away
    if (HANDLE t = CreateThread(nullptr, 0, di_scan_thread, nullptr, 0, nullptr)) CloseHandle(t);
    else g_di = nullptr;
}

// ---- SDL2: most controllers. Adapted from ReFury (recomp/runtime/frontend/fe_input.cpp, the same lineage),
// as the four recomps share it. SDL2.dll and gamecontrollerdb.txt sit next to the exe (Setup installs them);
// SDL's game-controller layer knows thousands of pads and adapters and where their buttons are (its built-in
// list plus gamecontrollerdb.txt, the community SDL_GameControllerDB): Xbox, PlayStation, Switch, 8BitDo, the
// Mayflash Saturn adapter, Retro-Bit Genesis pads, arcade sticks... Each of those is presented in the Xbox
// layout (A B X Y, bumpers, triggers, D-pad, sticks) in g_slot, so the schemes work on it as they are.
// A device SDL has no entry for is read as a plain joystick: buttons 1-32 (btn1 ... in controls.ini), its
// hat as the D-pad, its first two axes as the left stick; and it only takes part from the first press of one
// of its buttons or its hat (some keyboards, Keychron's for one, also present a 16-button gamepad).
// Without SDL2.dll the game reads XInput and DirectInput itself (above). Only the few SDL2 functions needed
// are declared here (SDL2's stable C ABI); the dll is loaded at run time.
namespace sdl {
struct GUID { uint8_t data[16]; };
typedef void Controller;
typedef void Joystick;
typedef void RWops;
enum { INIT_GAMECONTROLLER = 0x2000, IGNORE_EVENTS = 0 };
enum { B_A, B_B, B_X, B_Y, B_BACK, B_GUIDE, B_START, B_LS, B_RS, B_LB, B_RB, B_UP, B_DOWN, B_LEFT, B_RIGHT };
enum { AX_LX, AX_LY, AX_RX, AX_RY, AX_LT, AX_RT };
enum { HAT_UP = 1, HAT_RIGHT = 2, HAT_DOWN = 4, HAT_LEFT = 8 };
static int (*Init)(uint32_t);
static int (*SetHint)(const char*, const char*);
static RWops* (*RWFromFile)(const char*, const char*);
static int (*AddMappingsFromRW)(RWops*, int);
static int (*NumJoysticks)(void);
static int (*IsGameController)(int);
static int32_t (*JoystickGetDeviceInstanceID)(int);
static const char* (*JoystickNameForIndex)(int);
static Controller* (*ControllerOpen)(int);
static void (*ControllerClose)(Controller*);
static int (*ControllerGetAttached)(Controller*);
static const char* (*ControllerName)(Controller*);
static uint8_t (*ControllerGetButton)(Controller*, int);
static int16_t (*ControllerGetAxis)(Controller*, int);
static void (*ControllerUpdate)(void);
static int (*ControllerEventState)(int);
static int (*JoystickEventState)(int);
static const char* (*GetError)(void);
static Joystick* (*JoystickOpen)(int);
static void (*JoystickClose)(Joystick*);
static int (*JoystickNumButtons)(Joystick*);
static uint8_t (*JoystickGetButton)(Joystick*, int);
static int (*JoystickNumHats)(Joystick*);
static uint8_t (*JoystickGetHat)(Joystick*, int);
static int (*JoystickNumAxes)(Joystick*);
static int16_t (*JoystickGetAxis)(Joystick*, int);
static int32_t (*JoystickInstanceID)(Joystick*);
static int (*JoystickGetAttached)(Joystick*);
}

static bool g_sdl;
static sdl::Controller* g_sdl_pad[4];          // known controllers, read into g_slot
static int32_t g_sdl_id[4] = {-1, -1, -1, -1};
static char g_sdl_name[4][48];
struct SdlRaw { sdl::Joystick* js; int32_t id; char name[48]; unsigned joined; PadRaw st; };
static SdlRaw g_sraw[8];                        // devices SDL has no entry for
static int g_sdl_look;                          // frames until we look for new devices

static std::string exe_folder() {
    char p[MAX_PATH];
    const DWORD n = GetModuleFileNameA(nullptr, p, MAX_PATH);
    std::string s(p, n);
    const size_t c = s.find_last_of("\\/");
    return c == std::string::npos ? std::string() : s.substr(0, c + 1);
}

static bool sdl_load() {
    const std::string dir = exe_folder();
    HMODULE h = LoadLibraryA((dir + "SDL2.dll").c_str());
    if (!h) { fe_log("[input] no SDL2.dll next to the game; reading XInput and DirectInput directly"); return false; }
    bool ok = true;
    auto get = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(h, name)));
        if (!fn) ok = false;
    };
    get(sdl::Init, "SDL_Init");
    get(sdl::SetHint, "SDL_SetHint");
    get(sdl::RWFromFile, "SDL_RWFromFile");
    get(sdl::AddMappingsFromRW, "SDL_GameControllerAddMappingsFromRW");
    get(sdl::NumJoysticks, "SDL_NumJoysticks");
    get(sdl::IsGameController, "SDL_IsGameController");
    get(sdl::JoystickGetDeviceInstanceID, "SDL_JoystickGetDeviceInstanceID");
    get(sdl::JoystickNameForIndex, "SDL_JoystickNameForIndex");
    get(sdl::ControllerOpen, "SDL_GameControllerOpen");
    get(sdl::ControllerClose, "SDL_GameControllerClose");
    get(sdl::ControllerGetAttached, "SDL_GameControllerGetAttached");
    get(sdl::ControllerName, "SDL_GameControllerName");
    get(sdl::ControllerGetButton, "SDL_GameControllerGetButton");
    get(sdl::ControllerGetAxis, "SDL_GameControllerGetAxis");
    get(sdl::ControllerUpdate, "SDL_GameControllerUpdate");
    get(sdl::ControllerEventState, "SDL_GameControllerEventState");
    get(sdl::JoystickEventState, "SDL_JoystickEventState");
    get(sdl::GetError, "SDL_GetError");
    get(sdl::JoystickOpen, "SDL_JoystickOpen");
    get(sdl::JoystickClose, "SDL_JoystickClose");
    get(sdl::JoystickNumButtons, "SDL_JoystickNumButtons");
    get(sdl::JoystickGetButton, "SDL_JoystickGetButton");
    get(sdl::JoystickNumHats, "SDL_JoystickNumHats");
    get(sdl::JoystickGetHat, "SDL_JoystickGetHat");
    get(sdl::JoystickNumAxes, "SDL_JoystickNumAxes");
    get(sdl::JoystickGetAxis, "SDL_JoystickGetAxis");
    get(sdl::JoystickInstanceID, "SDL_JoystickInstanceID");
    get(sdl::JoystickGetAttached, "SDL_JoystickGetAttached");
    if (!ok) { fe_log("[input] SDL2.dll is missing functions; reading XInput and DirectInput directly"); return false; }
    // read the controllers whether or not the game window has focus (the game decides that itself), and not
    // through SDL's own event queue (nothing here empties it): the state is read each frame instead
    sdl::SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    if (sdl::Init(sdl::INIT_GAMECONTROLLER) != 0) {
        fe_log("[input] SDL could not start its controller support (%s); reading XInput and DirectInput directly", sdl::GetError());
        return false;
    }
    sdl::ControllerEventState(sdl::IGNORE_EVENTS);
    sdl::JoystickEventState(sdl::IGNORE_EVENTS);
    if (sdl::RWops* rw = sdl::RWFromFile((dir + "gamecontrollerdb.txt").c_str(), "rb")) {
        const int n = sdl::AddMappingsFromRW(rw, 1);
        fe_log("[input] controller list: %d entries from gamecontrollerdb.txt", n);
    }
    return true;
}

static void sdl_open(int index) {
    int slot = -1;
    for (int i = 0; i < 4; i++) if (!g_sdl_pad[i]) { slot = i; break; }
    if (slot < 0) return;
    sdl::Controller* c = sdl::ControllerOpen(index);
    if (!c) return;
    g_sdl_pad[slot] = c;
    g_sdl_id[slot] = sdl::JoystickGetDeviceInstanceID(index);
    const char* name = sdl::ControllerName(c);
    snprintf(g_sdl_name[slot], sizeof g_sdl_name[slot], "%s", name && *name ? name : "Controller");
    fe_log("[input] controller connected: %s", g_sdl_name[slot]);
}

static void sdl_poll() {
    sdl::ControllerUpdate();                      // (also updates the plain joysticks, and sees plugging in and out)
    for (int i = 0; i < 4; i++)
        if (g_sdl_pad[i] && !sdl::ControllerGetAttached(g_sdl_pad[i])) {
            fe_log("[input] controller disconnected: %s", g_sdl_name[i]);
            sdl::ControllerClose(g_sdl_pad[i]);
            g_sdl_pad[i] = nullptr; g_sdl_id[i] = -1; g_sdl_name[i][0] = 0;
        }
    for (SdlRaw& r : g_sraw)
        if (r.js && !sdl::JoystickGetAttached(r.js)) {
            if (r.joined) fe_log("[input] controller disconnected: %s", r.name);
            sdl::JoystickClose(r.js);
            r = {};
        }
    if (g_sdl_look-- <= 0) {                      // new devices: about twice a second (and on WM_DEVICECHANGE)
        g_sdl_look = 30;
        const int n = sdl::NumJoysticks();
        for (int j = 0; j < n; j++) {
            const int32_t id = sdl::JoystickGetDeviceInstanceID(j);
            bool known = false;
            for (int i = 0; i < 4; i++) known |= g_sdl_id[i] == id;
            for (SdlRaw& r : g_sraw) known |= r.js && r.id == id;
            if (known) continue;
            if (sdl::IsGameController(j)) { sdl_open(j); continue; }
            for (SdlRaw& r : g_sraw)
                if (!r.js) {
                    if (!(r.js = sdl::JoystickOpen(j))) break;
                    r.id = id;
                    const char* name = sdl::JoystickNameForIndex(j);
                    snprintf(r.name, sizeof r.name, "%s", name && *name ? name : "Game controller");
                    fe_log("[input] %s: not in the controller list; it takes part from the first press of one of "
                           "its buttons (%d buttons, %d axes, %d hats)", r.name, sdl::JoystickNumButtons(r.js),
                           sdl::JoystickNumAxes(r.js), sdl::JoystickNumHats(r.js));
                    break;
                }
        }
    }
    static const struct { int b; uint16_t bit; } k_map[] = {
        {sdl::B_A, 0x1000}, {sdl::B_B, 0x2000}, {sdl::B_X, 0x4000}, {sdl::B_Y, 0x8000}, {sdl::B_BACK, 0x0020},
        {sdl::B_START, 0x0010}, {sdl::B_LS, 0x0040}, {sdl::B_RS, 0x0080}, {sdl::B_LB, 0x0100}, {sdl::B_RB, 0x0200},
        {sdl::B_UP, 0x0001}, {sdl::B_DOWN, 0x0002}, {sdl::B_LEFT, 0x0004}, {sdl::B_RIGHT, 0x0008},
    };
    auto neg = [](int16_t v) { return (int16_t)(v == -32768 ? 32767 : -v); };   // SDL: down is +; XInput: up is +
    auto clampx = [](int16_t v) { return (int16_t)(v == -32768 ? -32767 : v); };
    for (int i = 0; i < 4; i++) {
        PadRaw& p = g_slot[i];
        sdl::Controller* c = g_sdl_pad[i];
        p = {};
        if (!c) continue;
        p.connected = 1;
        for (auto& m : k_map) if (sdl::ControllerGetButton(c, m.b)) p.buttons |= m.bit;
        p.lx = clampx(sdl::ControllerGetAxis(c, sdl::AX_LX));
        p.ly = neg(sdl::ControllerGetAxis(c, sdl::AX_LY));
        p.rx = clampx(sdl::ControllerGetAxis(c, sdl::AX_RX));
        p.ry = neg(sdl::ControllerGetAxis(c, sdl::AX_RY));
        p.lt = (uint8_t)(std::max<int>(0, sdl::ControllerGetAxis(c, sdl::AX_LT)) >> 7);
        p.rt = (uint8_t)(std::max<int>(0, sdl::ControllerGetAxis(c, sdl::AX_RT)) >> 7);
    }
    static unsigned joins;
    for (SdlRaw& r : g_sraw) {
        PadRaw& s = r.st;
        s = {};
        if (!r.js) continue;
        s.connected = 1;
        const int nb = std::min(sdl::JoystickNumButtons(r.js), 32);
        for (int b = 0; b < nb; b++) if (sdl::JoystickGetButton(r.js, b)) s.jb |= 1u << b;
        if (sdl::JoystickNumHats(r.js) > 0) {
            const uint8_t h = sdl::JoystickGetHat(r.js, 0);
            s.buttons = (h & sdl::HAT_UP ? 0x1 : 0) | (h & sdl::HAT_DOWN ? 0x2 : 0) | (h & sdl::HAT_LEFT ? 0x4 : 0) |
                        (h & sdl::HAT_RIGHT ? 0x8 : 0);
        }
        const int na = sdl::JoystickNumAxes(r.js);
        if (na >= 2) { s.lx = clampx(sdl::JoystickGetAxis(r.js, 0)); s.ly = neg(sdl::JoystickGetAxis(r.js, 1)); }
        if (!r.joined && (s.jb || s.buttons)) {
            r.joined = ++joins;
            fe_log("[input] %s: first button press, in use (buttons are BTN 1 ... on the Controls page)", r.name);
        }
    }
}

void pad_devices_changed(void) {
    g_sdl_look = 0;                        // SDL: look for new devices now
    for (int& r : g_retry) r = 0;          // look at the empty XInput slots again now
    if (g_scan_wake) SetEvent(g_scan_wake);
}

// Take what the scan found: new controllers, and the end of the ones no longer attached.
static void di_take_scan(void) {
    if (!TryAcquireSRWLockExclusive(&g_scan_lock)) return;
    if (g_scan_done) {
        g_scan_done = false;
        for (size_t i = 0; i < g_dpads.size();) {
            if (has_guid(g_scan_attached, g_dpads[i].guid)) { i++; continue; }
            fe_log("[input] %s unplugged", g_dpads[i].name);
            g_dpads[i].dev->Unacquire();
            g_dpads[i].dev->Release();
            g_dpads.erase(g_dpads.begin() + (ptrdiff_t)i);
        }
        g_dpads.insert(g_dpads.end(), g_scan_new.begin(), g_scan_new.end());
        g_scan_new.clear();
        g_scan_open.clear();
        for (auto& p : g_dpads) g_scan_open.push_back(p.guid);
    }
    ReleaseSRWLockExclusive(&g_scan_lock);
}

static int16_t axis(LONG v) { return (int16_t)(v < -32767 ? -32767 : v > 32767 ? 32767 : v); }

// The hat: hundredths of a degree clockwise from up, or centred -> XInput's D-pad bits (1 up 2 down 4 left 8 right).
static uint16_t hat_bits(DWORD pov) {
    if (LOWORD(pov) == 0xFFFF) return 0;
    static const uint16_t dirs[8] = {0x1, 0x1 | 0x8, 0x8, 0x2 | 0x8, 0x2, 0x2 | 0x4, 0x4, 0x1 | 0x4};
    return dirs[((pov % 36000) + 2250) / 4500 % 8];
}

static void di_read(DiPad& p) {
    if (!p.st.connected && p.retry > 0) { p.retry--; return; }
    JoyState js = {};
    p.dev->Poll();
    HRESULT hr = p.dev->GetDeviceState(sizeof js, &js);
    if (FAILED(hr)) {                      // lost (another program took it, the PC slept): take it back
        p.dev->Acquire();
        p.dev->Poll();
        hr = p.dev->GetDeviceState(sizeof js, &js);
    }
    const int was = p.st.connected;
    if (FAILED(hr)) {
        p.st = {};
        p.retry = 60;
        if (was) { fe_log("[input] %s stopped answering", p.name); pad_devices_changed(); }
        return;
    }
    if (!was) fe_log("[input] %s ready", p.name);
    PadRaw& s = p.st;
    s = {};
    s.connected = 1;
    s.lx = axis(js.ax[0]);
    s.ly = axis(-js.ax[1]);                                  // DirectInput's Y grows downwards
    if (p.right == 1) { s.rx = axis(js.ax[2]); s.ry = axis(-js.ax[5]); }
    if (p.right == 2) { s.rx = axis(js.ax[3]); s.ry = axis(-js.ax[4]); }
    for (int i = 0; i < 32; i++) if (js.btn[i] & 0x80) s.jb |= 1u << i;
    s.buttons = hat_bits(js.pov[0]);
    static unsigned joins;
    if (!p.joined && (s.jb || s.buttons)) { p.joined = ++joins; fe_log("[input] %s: first button press, in use", p.name); }
}

void pad_init(void) {
    if (g_pad_tried) return;
    g_pad_tried = true;
    if (!getenv("SAMS64_NO_SDL") && sdl_load()) { g_sdl = true; fe_log("[input] controllers via SDL"); return; }
    bool x = false;
    for (const char* dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"}) {
        if (HMODULE h = LoadLibraryA(dll)) {
            g_get = (XInputGetStateFn)(void*)GetProcAddress(h, "XInputGetState");
            if (g_get) { fe_log("[input] Xbox-style controllers via %s", dll); x = true; break; }
        }
    }
    if (!x) fe_log("[input] no XInput found");
    di_init();
}

void pad_poll(void) {
    pad_init();
    if (g_sdl) { sdl_poll(); return; }
    if (g_get) {
        for (int i = 0; i < 4; i++) {
            if (!g_slot[i].connected && g_retry[i] > 0) { g_retry[i]--; continue; }
            XState st = {};
            int was = g_slot[i].connected;
            if (g_get((DWORD)i, &st) == ERROR_SUCCESS) {
                g_slot[i] = {};
                g_slot[i].connected = 1;
                g_slot[i].buttons = st.Gamepad.wButtons;
                g_slot[i].lt = st.Gamepad.bLeftTrigger;
                g_slot[i].rt = st.Gamepad.bRightTrigger;
                g_slot[i].lx = st.Gamepad.sThumbLX;
                g_slot[i].ly = st.Gamepad.sThumbLY;
                g_slot[i].rx = st.Gamepad.sThumbRX;
                g_slot[i].ry = st.Gamepad.sThumbRY;
            } else {
                memset(&g_slot[i], 0, sizeof g_slot[i]);
                g_retry[i] = 120;     // look again in about two seconds
            }
            if (was != g_slot[i].connected)
                fe_log("[input] XInput slot %d %s", i, g_slot[i].connected ? "connected" : "disconnected");
        }
    }
    if (g_di) {
        di_take_scan();
        for (auto& p : g_dpads) di_read(p);
        std::stable_sort(g_dpads.begin(), g_dpads.end(), [](const DiPad& a, const DiPad& b) {
            return (a.joined ? a.joined : ~0u) < (b.joined ? b.joined : ~0u);
        });
    }
}

static int src_held(int src, const PadRaw* p) {
    if (src <= SRC_NONE || src >= SRC_COUNT) return 0;
    if (src >= SRC_J1) return (p->jb >> (src - SRC_J1)) & 1;
    if (src == SRC_LT) return p->lt > 30;
    if (src == SRC_RT) return p->rt > 30;
    return (p->buttons & k_xbits[src]) != 0;
}

static uint64_t held_sources(const PadRaw* p) {
    uint64_t m = 0;
    if (!p->connected) return 0;
    for (int s = 1; s < SRC_COUNT; s++) if (src_held(s, p)) m |= SRC_BIT(s);
    return m;
}

static int g_swap;      // controls.ini swap_controllers

// The first connected controller is player 1 and the second is player 2 (the other way round with
// swap_controllers): first the controllers in the Xbox layout (XInput's, or the ones SDL knows), in slot
// order, then the others in the order they were first pressed.
static const PadRaw* nth_pad(int n, const char** name) {
    for (int i = 0; i < 4; i++)
        if (g_slot[i].connected && n-- == 0) { if (name) *name = g_sdl ? g_sdl_name[i] : "Xbox controller"; return &g_slot[i]; }
    for (auto& p : g_dpads) if (p.joined && p.st.connected && n-- == 0) { if (name) *name = p.name; return &p.st; }
    // SDL's plain joysticks, in the order of their first press
    for (unsigned after = 0;;) {
        const SdlRaw* next = nullptr;
        for (const SdlRaw& r : g_sraw)
            if (r.js && r.joined > after && (!next || r.joined < next->joined)) next = &r;
        if (!next) return nullptr;
        if (n-- == 0) { if (name) *name = next->name; return &next->st; }
        after = next->joined;
    }
}
static const PadRaw* player_pad(int player, const char** name = nullptr) { return nth_pad((player & 1) ^ g_swap, name); }
static bool is_dinput(const PadRaw* p) { return p && (p < g_slot || p >= g_slot + 4); }
int pad_player_connected(int player) { return player_pad(player) != nullptr; }
const char* pad_player_name(int player) { const char* n = nullptr; return player_pad(player, &n) ? n : nullptr; }
uint64_t pad_held_all(void) {
    uint64_t m = 0;
    for (auto& s : g_slot) m |= held_sources(&s);
    for (auto& p : g_dpads) m |= held_sources(&p.st);      // (an unjoined one holds nothing yet: it joins at its first press)
    for (auto& r : g_sraw) m |= held_sources(&r.st);
    return m;
}
int pad_stick_dir(void) {
    int d = 0;
    auto one = [&](const PadRaw& s) {
        if (!s.connected) return;
        if (s.ly > 20000) d |= 1;
        if (s.ly < -20000) d |= 2;
        if (s.lx < -20000) d |= 4;
        if (s.lx > 20000) d |= 8;
    };
    for (auto& s : g_slot) one(s);
    for (auto& p : g_dpads) if (p.joined) one(p.st);
    for (auto& r : g_sraw) if (r.joined) one(r.st);
    return d;
}

const char* pad_src_name(int src) {
    static const char* n[SRC_J1] = {
        "\xE2\x80\x94", "D-UP", "D-DOWN", "D-LEFT", "D-RIGHT", "MENU", "VIEW", "LS", "RS",
        "LB", "RB", "A", "B", "X", "Y", "LT", "RT",
    };
    static char j[32][12];
    if (src >= SRC_J1 && src < SRC_COUNT) {
        char* b = j[src - SRC_J1];
        if (!b[0]) snprintf(b, sizeof j[0], "BTN %d", src - SRC_J1 + 1);
        return b;
    }
    return src >= 0 && src < SRC_J1 ? n[src] : "?";
}

// ---------------------------------------------------------------- keyboard key names
static const struct { int vk; const char* name; const char* shown; } k_keys[] = {
    {VK_UP, "up", "\xE2\x86\x91"}, {VK_DOWN, "down", "\xE2\x86\x93"}, {VK_LEFT, "left", "\xE2\x86\x90"},
    {VK_RIGHT, "right", "\xE2\x86\x92"}, {VK_SPACE, "space", "Space"}, {VK_RETURN, "enter", "Enter"},
    {VK_SHIFT, "shift", "Shift"}, {VK_CONTROL, "ctrl", "Ctrl"}, {VK_MENU, "alt", "Alt"},
    {VK_LSHIFT, "lshift", "L Shift"}, {VK_RSHIFT, "rshift", "R Shift"}, {VK_LCONTROL, "lctrl", "L Ctrl"},
    {VK_RCONTROL, "rctrl", "R Ctrl"}, {VK_BACK, "backspace", "Backspace"}, {VK_INSERT, "insert", "Ins"},
    {VK_DELETE, "delete", "Del"}, {VK_HOME, "home", "Home"}, {VK_END, "end", "End"}, {VK_PRIOR, "pageup", "PgUp"},
    {VK_NEXT, "pagedown", "PgDn"}, {VK_OEM_1, "semicolon", ";"}, {VK_OEM_2, "slash", "/"}, {VK_OEM_3, "backquote", "`"},
    {VK_OEM_4, "lbracket", "["}, {VK_OEM_5, "backslash", "\\"}, {VK_OEM_6, "rbracket", "]"}, {VK_OEM_7, "quote", "'"},
    {VK_OEM_COMMA, "comma", ","}, {VK_OEM_PERIOD, "period", "."}, {VK_OEM_MINUS, "minus", "-"}, {VK_OEM_PLUS, "equals", "="},
    {VK_NUMPAD0, "num0", "Num 0"}, {VK_NUMPAD1, "num1", "Num 1"}, {VK_NUMPAD2, "num2", "Num 2"}, {VK_NUMPAD3, "num3", "Num 3"},
    {VK_NUMPAD4, "num4", "Num 4"}, {VK_NUMPAD5, "num5", "Num 5"}, {VK_NUMPAD6, "num6", "Num 6"}, {VK_NUMPAD7, "num7", "Num 7"},
    {VK_NUMPAD8, "num8", "Num 8"}, {VK_NUMPAD9, "num9", "Num 9"}, {VK_ADD, "numplus", "Num +"}, {VK_SUBTRACT, "numminus", "Num -"},
    {VK_MULTIPLY, "numstar", "Num *"}, {VK_DIVIDE, "numslash", "Num /"}, {VK_DECIMAL, "numdot", "Num ."},
    {VK_F1, "f1", "F1"}, {VK_F3, "f3", "F3"}, {VK_F4, "f4", "F4"}, {VK_F5, "f5", "F5"}, {VK_F6, "f6", "F6"},
    {VK_F7, "f7", "F7"}, {VK_F8, "f8", "F8"}, {VK_F10, "f10", "F10"}, {VK_F12, "f12", "F12"},
};

static const char* key_name(int vk, bool shown) {
    static char buf[8][16];
    static int n;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        char* b = buf[n++ & 7];
        b[0] = (char)vk; b[1] = 0;
        return b;
    }
    for (auto& k : k_keys) if (k.vk == vk) return shown ? k.shown : k.name;
    if (vk == 0) return shown ? "\xE2\x80\x94" : "none";
    char* b = buf[n++ & 7];
    snprintf(b, 16, "vk%02X", vk);
    return b;
}

static int key_from_name(const char* s) {
    char low[32];
    size_t i = 0;
    for (; s[i] && i < sizeof low - 1; i++) low[i] = (char)tolower((unsigned char)s[i]);
    low[i] = 0;
    if (i == 1 && (isalpha((unsigned char)low[0]) || isdigit((unsigned char)low[0]))) return toupper((unsigned char)low[0]);
    if (!strcmp(low, "none")) return 0;
    for (auto& k : k_keys) if (!strcmp(low, k.name)) return k.vk;
    unsigned v;
    if (sscanf(low, "vk%x", &v) == 1 && v > 0 && v < 256) return (int)v;
    return -1;
}

// Keys the front end keeps for itself: the menu, full screen, the Test / Service buttons.
static bool key_reserved(int vk) {
    return vk == VK_ESCAPE || vk == VK_TAB || vk == VK_F11 || vk == VK_F9 || vk == VK_F2 || vk == '9' ||
           vk == VK_LWIN || vk == VK_RWIN;
}

// ---------------------------------------------------------------- bindings
// Each of a player's controls (FB_*: the stick's four directions, the buttons A B C D, Start, coin) has one
// keyboard key and any number of controller buttons (a set of SRC_* bits; the menu allows up to
// MAX_PAD_PER of an Xbox controller's, and as many of other controllers' numbered buttons). The same key or button may be on several controls. Each analogue stick is either the
// arcade stick or switched off.
//
// The controller side comes as a scheme: one of the ready-made layouts, or Custom, the player's own.
// Changing anything while on a ready-made scheme copies it to Custom and switches to that. Custom is kept
// when another scheme is chosen, so the player can go back to it. The keyboard is the same in every scheme.
enum { ROLE_STICK, ROLE_OFF, ROLE_COUNT };
enum { SCHEME_STANDARD, SCHEME_NEOGEO, SCHEME_SEGA, SCHEME_CUSTOM, SCHEME_COUNT };
enum { MAX_PAD_PER = 3 };
struct PadLayout {
    uint64_t pad[FB_COUNT];
    int stick[2];              // left, right: ROLE_*
};
struct Bindings {
    int key[2][FB_COUNT];
    int scheme[2];             // SCHEME_*
    PadLayout custom[2];
    float deadzone;            // sticks, 0..1 of full deflection
    // the save state buttons (SS_*): a key, and a controller button with or without a held button
    int ss_key[SS_COUNT];
    int ss_hold[SS_COUNT], ss_btn[SS_COUNT];   // SRC_*; hold SRC_NONE = the button on its own
};
static Bindings g_b;
static const char* const k_ss_names[SS_COUNT] = {"quick_save", "quick_load", "slot_prev", "slot_next", "undo_load",
                                                 "saves_page"};
static const char* k_fb_names[FB_COUNT] = {"up", "down", "left", "right", "a", "b", "c", "d", "start", "coin"};
static const char* const k_scheme_names[SCHEME_COUNT] = {"standard", "neogeo", "sega", "custom"};
static const char* const k_role_names[ROLE_COUNT] = {"stick", "off"};

// The cabinet has a stick and four buttons in a row: A weak slash, B strong slash, C kick, D the button
// that moves the fighter around the arena (with the stick).
// Other controllers (DirectInput) number their buttons, each make its own way, so both schemes give them
// what most do, as MAME does: buttons 1 2 3 4 are A B C D (on a Saturn or Mega Drive / Genesis pad that
// numbers its buttons A B C X Y Z, that is the bottom row and X), 10 Start and 9 coin (Select). A hat
// switch is the D-pad; a pad that sends its D-pad as the X/Y axes works through the left stick.
#define S(x) SRC_BIT(x)
#define DPAD S(SRC_DUP), S(SRC_DDOWN), S(SRC_DLEFT), S(SRC_DRIGHT)
static const PadLayout k_presets[SCHEME_CUSTOM] = {
    // Standard: the slashes on X and Y, kick on A, D on B and on the right bumper (easy to hold while moving).
    {{DPAD, S(SRC_X) | SRC_J(1), S(SRC_Y) | SRC_J(2), S(SRC_A) | SRC_J(3), S(SRC_B) | S(SRC_RB) | SRC_J(4),
      S(SRC_START) | SRC_J(10), S(SRC_BACK) | SRC_J(9)}, {ROLE_STICK, ROLE_OFF}},
    // Neo Geo pad: the four buttons where a Neo Geo controller has them (A bottom, B right, C left, D top).
    {{DPAD, S(SRC_A) | SRC_J(1), S(SRC_B) | SRC_J(2), S(SRC_X) | SRC_J(3), S(SRC_Y) | SRC_J(4),
      S(SRC_START) | SRC_J(10), S(SRC_BACK) | SRC_J(9)}, {ROLE_STICK, ROLE_OFF}},
    // Saturn / Mega Drive pad, as SDL's controller list presents those (A B C on the bottom row come as A, B
    // and the right trigger; X Y Z on top as X, Y and a shoulder; the Saturn's L or the Mega Drive's Mode as
    // the left trigger): A B C = A B C, D on X (and on Z), coin on L / Mode (or Back), Start.
    {{DPAD, S(SRC_A) | SRC_J(1), S(SRC_B) | SRC_J(2), S(SRC_RT) | SRC_J(3), S(SRC_X) | S(SRC_LB) | S(SRC_RB) | SRC_J(4),
      S(SRC_START) | SRC_J(10), S(SRC_LT) | S(SRC_BACK) | SRC_J(9)}, {ROLE_STICK, ROLE_OFF}},
};
#undef DPAD
#undef S

static const PadLayout& layout(int pl) {
    return g_b.scheme[pl] == SCHEME_CUSTOM ? g_b.custom[pl] : k_presets[g_b.scheme[pl]];
}
// The layout to change: the player's own, starting from the scheme they were on.
static PadLayout& editable(int pl) {
    if (g_b.scheme[pl] != SCHEME_CUSTOM) {
        g_b.custom[pl] = k_presets[g_b.scheme[pl]];
        g_b.scheme[pl] = SCHEME_CUSTOM;
    }
    return g_b.custom[pl];
}

static void defaults(Bindings* b) {
    static const int p1[FB_COUNT] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, 'Z', 'X', 'C', 'V', '1', '5'};
    static const int p2[FB_COUNT] = {'R', 'F', 'D', 'G', 'A', 'S', 'Q', 'W', '2', '6'};
    memcpy(b->key[0], p1, sizeof p1);
    memcpy(b->key[1], p2, sizeof p2);
    for (int pl = 0; pl < 2; pl++) { b->scheme[pl] = SCHEME_STANDARD; b->custom[pl] = k_presets[SCHEME_STANDARD]; }
    b->deadzone = 0.35f;
    g_swap = 0;
    // save states: the same keys and buttons as in the other recomps (D:\Recomp Shared\TRACKER.md). RB, LB, LT,
    // Y and the D-pad may be the game's too, but not while Back is held (back_chords).
    static const int ssk[SS_COUNT] = {VK_F5, VK_F8, VK_F6, VK_F7, VK_F4, VK_F1};
    static const int ssb[SS_COUNT] = {SRC_RB, SRC_LB, SRC_DLEFT, SRC_DRIGHT, SRC_LT, SRC_Y};
    for (int i = 0; i < SS_COUNT; i++) { b->ss_key[i] = ssk[i]; b->ss_hold[i] = SRC_BACK; b->ss_btn[i] = ssb[i]; }
}

static int pad_from_name(const char* tok) {
    for (auto& n : k_pad_names) if (!_stricmp(tok, n.name)) return n.src;
    return -1;
}

static char* trim(char* s) {
    while (isspace((unsigned char)*s)) s++;
    char* e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static int name_index(const char* v, const char* const* names, int n) {
    for (int i = 0; i < n; i++) if (!_stricmp(v, names[i])) return i;
    return -1;
}

// controls.ini:  p1_scheme = standard   p1_a_key = Z   p1_a_pad = X   p1_left_stick = stick   ...
// The _pad and _stick lines are the player's Custom layout, whichever scheme is chosen.
static void load(Bindings* b, const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char* h = strchr(line, '#');
        if (h) *h = 0;
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(line), *val = trim(eq + 1);
        if (!strcmp(key, "stick_deadzone")) {
            float dz = 0;
            if (sscanf(val, "%f", &dz) == 1 && dz > 0.05f && dz < 0.95f) b->deadzone = dz;
            continue;
        }
        if (!strcmp(key, "swap_controllers")) { g_swap = atoi(val) ? 1 : 0; continue; }
        // save state buttons: quick_save_key = F5   quick_save_pad = BACK RB  (or one button, or none)
        bool ss_line = false;
        for (int i = 0; i < SS_COUNT && !ss_line; i++) {
            const size_t n = strlen(k_ss_names[i]);
            if (strncmp(key, k_ss_names[i], n) || key[n] != '_') continue;
            ss_line = true;
            if (!strcmp(key + n + 1, "key")) {
                const int vk = key_from_name(val);
                if (vk >= 0 && !key_reserved(vk)) b->ss_key[i] = vk;
            } else if (!strcmp(key + n + 1, "pad")) {
                int t[2] = {0, 0}, nt = 0;
                bool ok = true;
                for (char* tok = strtok(val, " ,+\t"); tok; tok = strtok(nullptr, " ,+\t")) {
                    const int src = pad_from_name(tok);
                    if (src < 0 || nt == 2) ok = false;
                    else if (src != SRC_NONE) t[nt++] = src;
                }
                if (ok && nt == 0) b->ss_hold[i] = b->ss_btn[i] = SRC_NONE;
                if (ok && nt == 1) { b->ss_hold[i] = SRC_NONE; b->ss_btn[i] = t[0]; }
                if (ok && nt == 2 && t[0] != t[1]) { b->ss_hold[i] = t[0]; b->ss_btn[i] = t[1]; }
            }
        }
        if (ss_line) continue;
        int pl = 0;
        char rest[32];
        if (sscanf(key, "p%d_%31s", &pl, rest) != 2 || pl < 1 || pl > 2) continue;
        pl--;
        if (!strcmp(rest, "scheme")) {
            const int s = name_index(val, k_scheme_names, SCHEME_COUNT);
            if (s >= 0) b->scheme[pl] = s;
            continue;
        }
        if (!strcmp(rest, "left_stick") || !strcmp(rest, "right_stick")) {
            const int r = name_index(val, k_role_names, ROLE_COUNT);
            if (r >= 0) b->custom[pl].stick[rest[0] == 'r'] = r;
            continue;
        }
        char* us = strrchr(rest, '_');
        if (!us) continue;
        *us = 0;
        const char *what = rest, *dev = us + 1;
        const int t = name_index(what, k_fb_names, FB_COUNT);
        if (t < 0) continue;
        if (!strcmp(dev, "key")) {
            int vk = key_from_name(val);
            if (vk >= 0 && !key_reserved(vk)) b->key[pl][t] = vk;
            else fe_log("[input] %s: unknown key '%s'", path, val);
        } else if (!strcmp(dev, "pad")) {
            // a list of controller buttons: "B RB btn4" (or "none")
            uint64_t mask = 0;
            bool ok = true;
            for (char* tok = strtok(val, " ,\t"); tok; tok = strtok(nullptr, " ,\t")) {
                int s = -1, n = 0;
                for (auto& k : k_pad_names) if (!_stricmp(tok, k.name)) s = k.src;
                if (s < 0 && !_strnicmp(tok, "btn", 3) && sscanf(tok + 3, "%d", &n) == 1 && n >= 1 && n <= 32)
                    s = SRC_J1 + n - 1;
                if (s < 0) { ok = false; fe_log("[input] %s: unknown controller button '%s'", path, tok); }
                else if (s != SRC_NONE) mask |= SRC_BIT(s);
            }
            if (ok) b->custom[pl].pad[t] = mask;
        }
    }
    fclose(f);
}

// The controller buttons in a set, in a fixed order (the order the menu shows them in): an Xbox
// controller's (and the D-pad), then other controllers' buttons 1-32.
static int pad_list(uint64_t mask, int* out) {
    static const int order[] = {SRC_LT, SRC_LB, SRC_RT, SRC_RB, SRC_A, SRC_B, SRC_X, SRC_Y, SRC_DUP, SRC_DDOWN,
                                SRC_DLEFT, SRC_DRIGHT, SRC_START, SRC_BACK, SRC_LS, SRC_RS};
    int n = 0;
    for (int s : order) if (mask & SRC_BIT(s)) out[n++] = s;
    for (int s = SRC_J1; s < SRC_COUNT; s++) if (mask & SRC_BIT(s)) out[n++] = s;
    return n;
}
static const char* pad_ini_name(int src) {
    static char b[8];
    if (src >= SRC_J1) { snprintf(b, sizeof b, "btn%d", src - SRC_J1 + 1); return b; }
    for (auto& k : k_pad_names) if (k.src == src) return k.name;
    return "none";
}

static void save(const Bindings* b, const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "# " GAME_NAME " controls (also editable in the in-game menu: Controls).\n"
               "# Keys: A-Z 0-9 up down left right space enter shift ctrl alt num0-num9 f1 ... or vkXX (hex), or none\n"
               "# Controller buttons: A B X Y LB RB LT RT START BACK LS RS DUP DDOWN DLEFT DRIGHT NONE (Xbox-style),\n"
               "#   and btn1 ... btn32: the buttons of a controller that is not in SDL's list (its\n"
               "#   D-pad is DUP DDOWN DLEFT DRIGHT, or the left stick). Several can share one control:\n"
               "#   p1_d_pad = B RB btn4. A key or button can be on several controls.\n"
               "# a b c d are the cabinet's four buttons: weak slash, strong slash, kick, and the D button.\n"
               "# scheme: standard, neogeo, sega (Saturn / Mega Drive pads) or custom. The _pad and _stick lines\n"
               "#   are the custom layout.\n"
               "# left_stick / right_stick: stick (it is the arcade stick) or off.\n"
               "# swap_controllers = 1: the first controller connected is player 2, the second player 1.\n"
               "# Fixed: Esc / Tab menu, F2 Test, 9 Service, F9 graphics, F11 or Alt+Enter full screen.\n"
               "# Save states: <action>_key, and <action>_pad = a button, or a held button and a button (BACK RB),\n"
               "#   or none. Actions: quick_save quick_load slot_prev slot_next undo_load saves_page.\n\n");
    for (int pl = 0; pl < 2; pl++) {
        fprintf(f, "p%d_scheme = %s\n", pl + 1, k_scheme_names[b->scheme[pl] % SCHEME_COUNT]);
        for (int t = 0; t < FB_COUNT; t++) {
            fprintf(f, "p%d_%s_key = %s\n", pl + 1, k_fb_names[t], key_name(b->key[pl][t], false));
            int list[SRC_COUNT];
            const int n = pad_list(b->custom[pl].pad[t], list);
            fprintf(f, "p%d_%s_pad =", pl + 1, k_fb_names[t]);
            for (int i = 0; i < n; i++) fprintf(f, " %s", pad_ini_name(list[i]));
            fprintf(f, n ? "\n" : " none\n");
        }
        fprintf(f, "p%d_left_stick = %s\n", pl + 1, k_role_names[b->custom[pl].stick[0] % ROLE_COUNT]);
        fprintf(f, "p%d_right_stick = %s\n\n", pl + 1, k_role_names[b->custom[pl].stick[1] % ROLE_COUNT]);
    }
    fprintf(f, "stick_deadzone = %.2f\n", b->deadzone);
    fprintf(f, "swap_controllers = %d\n", g_swap);

    auto pad_word = [](int src) { for (auto& k : k_pad_names) if (k.src == src) return k.name; return "none"; };
    for (int i = 0; i < SS_COUNT; i++) {
        fprintf(f, "%s_key = %s\n", k_ss_names[i], key_name(b->ss_key[i], false));
        if (!b->ss_btn[i]) fprintf(f, "%s_pad = none\n", k_ss_names[i]);
        else if (b->ss_hold[i]) fprintf(f, "%s_pad = %s %s\n", k_ss_names[i], pad_word(b->ss_hold[i]), pad_word(b->ss_btn[i]));
        else fprintf(f, "%s_pad = %s\n", k_ss_names[i], pad_word(b->ss_btn[i]));
    }
    fclose(f);
}

void bind_defaults(void) { float dz = g_b.deadzone; defaults(&g_b); g_b.deadzone = dz; bind_save(); }
void bind_save(void) { if (!g_no_save) save(&g_b, fe_path("controls.ini").c_str()); }
int bind_deadzone_percent(void) { return (int)lroundf(g_b.deadzone * 100); }
void bind_set_deadzone_percent(int p) { g_b.deadzone = (float)p / 100.0f; bind_save(); }
// Remappable actions: player * 16 + FB_*.
static int action_pl(int action) { return action / 16 & 1; }
static int action_fb(int action) { const int t = action % 16; return t < FB_COUNT ? t : 0; }
// The menu shows (and counts) one kind of controller's buttons: other controllers' numbered buttons when
// the player's controller is one, else an Xbox controller's. The D-pad is both kinds'.
static const uint64_t k_xbox_mask = SRC_BIT(SRC_J1) - 1;
static const uint64_t k_dpad_mask = SRC_BIT(SRC_DUP) | SRC_BIT(SRC_DDOWN) | SRC_BIT(SRC_DLEFT) | SRC_BIT(SRC_DRIGHT);
static uint64_t shown_mask(int pl) { return is_dinput(player_pad(pl)) ? ~k_xbox_mask | k_dpad_mask : k_xbox_mask; }
static int ss_of(int action) { const int i = action - SS_ACTION; return i >= 0 && i < SS_COUNT ? i : -1; }
int bind_pad_count(int action) {
    if (const int i = ss_of(action); i >= 0) return !g_b.ss_btn[i] ? 0 : g_b.ss_hold[i] ? 2 : 1;
    int list[SRC_COUNT];
    const int pl = action_pl(action);
    return pad_list(layout(pl).pad[action_fb(action)] & shown_mask(pl), list);
}
const char* bind_pad_at(int action, int i) {
    if (const int s = ss_of(action); s >= 0) {
        if (!g_b.ss_btn[s]) return pad_src_name(SRC_NONE);
        return pad_src_name(g_b.ss_hold[s] && i == 0 ? g_b.ss_hold[s] : g_b.ss_btn[s]);
    }
    int list[SRC_COUNT];
    const int pl = action_pl(action);
    const int n = pad_list(layout(pl).pad[action_fb(action)] & shown_mask(pl), list);
    return i >= 0 && i < n ? pad_src_name(list[i]) : pad_src_name(SRC_NONE);
}
const char* bind_pad_name(int action) { return bind_pad_at(action, 0); }
const char* bind_key_name(int action) {
    if (const int s = ss_of(action); s >= 0) return key_name(g_b.ss_key[s], true);
    return key_name(g_b.key[action_pl(action)][action_fb(action)], true);
}
// A controller button pressed while remapping: one that is already on this control comes off it; another is
// added. 1 added, 0 taken off, -1 the control is full. (The scheme becomes Custom.) The limit counts the
// buttons of one kind of controller (Xbox, or other) only.
int bind_toggle_pad(int action, int src) {
    const int pl = action_pl(action), t = action_fb(action);
    if (src <= SRC_NONE || src >= SRC_COUNT) return -1;
    const uint64_t bit = SRC_BIT(src), kind = src >= SRC_J1 ? ~k_xbox_mask : k_xbox_mask;
    int list[SRC_COUNT];
    if (!(layout(pl).pad[t] & bit) && pad_list(layout(pl).pad[t] & kind, list) >= MAX_PAD_PER) return -1;
    uint64_t* row = editable(pl).pad;
    const int r = row[t] & bit ? 0 : 1;
    row[t] ^= bit;
    bind_save();
    return r;
}
void bind_clear_pad(int action) {
    if (const int s = ss_of(action); s >= 0) { g_b.ss_hold[s] = g_b.ss_btn[s] = SRC_NONE; bind_save(); return; }
    editable(action_pl(action)).pad[action_fb(action)] = 0; bind_save();
}
int bind_set_key(int action, int vk) {
    if (key_reserved(vk) || vk <= 0 || vk > 255) return 0;
    if (const int s = ss_of(action); s >= 0) {      // a save state key can't be a player's key, nor the other way round
        for (int pl = 0; pl < 2; pl++) for (int t = 0; t < FB_COUNT; t++) if (g_b.key[pl][t] == vk) return 0;
        for (int i = 0; i < SS_COUNT; i++) if (i != s && g_b.ss_key[i] == vk) g_b.ss_key[i] = 0;   // it moves here
        g_b.ss_key[s] = vk;
        bind_save();
        return 1;
    }
    for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_key[i] == vk) return 0;
    g_b.key[action_pl(action)][action_fb(action)] = vk;
    bind_save();
    return 1;
}
// Sticks: index = player * 2 + (0 left, 1 right); value ROLE_*.
int bind_stick(int index) { return layout(index / 2 & 1).stick[index & 1]; }
void bind_set_stick(int index, int v) {
    editable(index / 2 & 1).stick[index & 1] = v < 0 || v >= ROLE_COUNT ? ROLE_STICK : v;
    bind_save();
}
int bind_scheme(int player) { return g_b.scheme[player & 1]; }
int bind_swap(void) { return g_swap; }
void bind_set_swap(int on) { g_swap = on ? 1 : 0; bind_save(); }
// The controller buttons on either player's Start, and on coin: held together, they open the menu (on an
// Xbox controller in the Standard scheme, Back + Start).
uint64_t bind_menu_start_bits(void) { return layout(0).pad[FB_START] | layout(1).pad[FB_START]; }
uint64_t bind_menu_coin_bits(void) { return layout(0).pad[FB_COIN] | layout(1).pad[FB_COIN]; }

// The open menu on the players' own game controls (System > Game buttons in the menu; TRACKER 6a, ReSho64 issue #3,
// for arcade cabinets). A key or button does one thing only: one that already has a job in the menu (the arrows,
// Enter, Esc, Q / E..., and an Xbox-layout controller's named buttons and D-pad) keeps it; any other one that is
// on a game control does that control's menu job. A DirectInput controller's numbered buttons are the exception:
// their fixed jobs (1 choose, 2 back, 5 / 6 tabs) are only a guess, so a numbered button on a game control
// does the game control's job instead.
int bind_key_game_control(int vk) {
    if (vk <= 0) return -1;
    for (int pl = 0; pl < 2; pl++)
        for (int t = 0; t < FB_COUNT; t++) if (g_b.key[pl][t] == vk) return t;
    return -1;
}
unsigned bind_pad_game_controls(uint64_t* numbered) {
    const uint64_t named = k_dpad_mask | SRC_BIT(SRC_START) | SRC_BIT(SRC_BACK) | SRC_BIT(SRC_LB) | SRC_BIT(SRC_RB) |
                           SRC_BIT(SRC_A) | SRC_BIT(SRC_B) | SRC_BIT(SRC_X) | SRC_BIT(SRC_Y);
    unsigned m = 0;
    uint64_t used = 0;
    for (int pl = 0; pl < 2; pl++) {
        const PadRaw* p = player_pad(pl);
        if (!p) continue;
        const uint64_t held = held_sources(p) & ~named;
        const PadLayout& L = layout(pl);
        for (int t = 0; t < FB_COUNT; t++) {
            used |= L.pad[t];
            if (held & L.pad[t]) m |= 1u << t;
        }
    }
    if (numbered) *numbered = used & ~k_xbox_mask;
    return m;
}
void bind_set_scheme(int player, int v) {
    g_b.scheme[player & 1] = v < 0 || v >= SCHEME_COUNT ? SCHEME_STANDARD : v;
    bind_save();
}

// ---- the save state buttons
int bind_ss_key(int ss) { return ss >= 0 && ss < SS_COUNT ? g_b.ss_key[ss] : 0; }
void bind_ss_pad(int ss, int* hold, int* btn) {
    *hold = ss >= 0 && ss < SS_COUNT ? g_b.ss_hold[ss] : 0;
    *btn = ss >= 0 && ss < SS_COUNT ? g_b.ss_btn[ss] : 0;
}
// "VIEW + RB" or "F5", for the menu's hints; "" if none
const char* bind_ss_text(int ss, int pad) {
    static char buf[4][48];
    static int k;
    char* b = buf[k++ & 3];
    b[0] = 0;
    if (ss < 0 || ss >= SS_COUNT) return b;
    if (!pad) { if (g_b.ss_key[ss]) snprintf(b, 48, "%s", key_name(g_b.ss_key[ss], true)); }
    else if (g_b.ss_btn[ss] && g_b.ss_hold[ss]) snprintf(b, 48, "%s + %s", pad_src_name(g_b.ss_hold[ss]), pad_src_name(g_b.ss_btn[ss]));
    else if (g_b.ss_btn[ss]) snprintf(b, 48, "%s", pad_src_name(g_b.ss_btn[ss]));
    return b;
}
static bool game_uses(int src) {
    for (int pl = 0; pl < 2; pl++)
        for (int t = 0; t < FB_COUNT; t++) if (layout(pl).pad[t] & SRC_BIT(src)) return true;
    return false;
}
int bind_set_ss_pad(int ss, int hold, int btn) {
    if (ss < 0 || ss >= SS_COUNT || btn <= 0 || btn >= SRC_COUNT || hold < 0 || hold >= SRC_COUNT || hold == btn) return 0;
    for (int i = 0; i < SS_COUNT; i++)                  // another save state button on the same buttons loses them
        if (i != ss && g_b.ss_btn[i] == btn && g_b.ss_hold[i] == hold) g_b.ss_hold[i] = g_b.ss_btn[i] = SRC_NONE;
    g_b.ss_hold[ss] = hold;
    g_b.ss_btn[ss] = btn;
    bind_save();
    int warn = 0;
    if (!hold && game_uses(btn)) warn |= 1;
    if (hold && hold != SRC_BACK && hold != SRC_START && game_uses(hold)) warn |= 2;
    return warn;
}
int bind_ss_hold(void) {
    for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_btn[i] && g_b.ss_hold[i]) return g_b.ss_hold[i];
    return SRC_NONE;
}
void bind_set_ss_hold(int src) {
    if (src <= 0 || src >= SRC_COUNT) return;
    for (int i = 0; i < SS_COUNT; i++)
        if (g_b.ss_btn[i] && g_b.ss_hold[i]) {
            if (g_b.ss_btn[i] == src) g_b.ss_btn[i] = g_b.ss_hold[i];   // (swap rather than lose the button)
            g_b.ss_hold[i] = src;
        }
    bind_save();
}

static bool key(int vk) { return vk > 0 && (GetAsyncKeyState(vk) & 0x8000) != 0; }

bool keys_bound_held(void) {
    if (!video_focused()) return false;
    for (auto& pl : g_b.key) for (int vk : pl) if (key(vk)) return true;
    return false;
}

void fe_controls_load(void) {
    defaults(&g_b);
    load(&g_b, fe_path("controls.ini").c_str());
}

// ---------------------------------------------------------------- what the game sees
static bool our_process_focused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// An analogue stick as the arcade's 8-way stick: 8 sectors of 45 degrees, so diagonals are as easy as
// straight directions.
static void stick_bits(int16_t sx, int16_t sy, bool* b) {
    float x = sx / 32767.0f, y = sy / 32767.0f;
    if (sqrtf(x * x + y * y) > g_b.deadzone) {
        float a = atan2f(y, x) * (180.0f / 3.14159265f);   // 0 = right, 90 = up
        int sector = (int)floorf((a + 22.5f) / 45.0f);
        sector = ((sector % 8) + 8) % 8;
        static const int8_t dx[8] = {1, 1, 0, -1, -1, -1, 0, 1}, dy[8] = {0, 1, 1, 1, 0, -1, -1, -1};
        if (dx[sector] > 0) b[FB_RIGHT] = true;
        if (dx[sector] < 0) b[FB_LEFT] = true;
        if (dy[sector] > 0) b[FB_UP] = true;
        if (dy[sector] < 0) b[FB_DOWN] = true;
    }
}

// Tests: SAMS64_TEST_HOLD="1600-1606:a,2500-2530:left,..." holds player 1's named controls (the names
// controls.ini uses) during those frames, as if a key bound to them were down; "lsx-" / "lsx+" push the left
// stick left / right and "rsx-" / "rsx+" the right one; "j1" ... "j32" hold that button of an other
// (DirectInput) controller as player 1's, "jup" "jdown" "jleft" "jright" its hat. Unlike an --input-script, which names the arcade's
// buttons directly, this goes through the player's bindings.
static void test_hold(bool* raw, int16_t* lx, int16_t* rx, uint64_t* held) {
    static const char* spec = getenv("SAMS64_TEST_HOLD");
    if (!spec) return;
    const unsigned frame = hw_frame_number();
    for (const char* p = spec; *p;) {
        unsigned f0 = 0, f1 = 0;
        char name[16] = {0};
        if (sscanf(p, "%u-%u:%15[a-z0-9+-]", &f0, &f1, name) == 3 && frame >= f0 && frame < f1) {
            for (int i = 0; i < FB_COUNT; i++) if (!strcmp(name, k_fb_names[i])) raw[i] = true;
            if (!strcmp(name, "lsx-")) *lx = -32767;
            if (!strcmp(name, "lsx+")) *lx = 32767;
            if (!strcmp(name, "rsx-")) *rx = -32767;
            if (!strcmp(name, "rsx+")) *rx = 32767;
            int n = 0;
            if (name[0] == 'j' && sscanf(name + 1, "%d", &n) == 1 && n >= 1 && n <= 32) *held |= SRC_J(n);
            if (!strcmp(name, "jup")) *held |= SRC_BIT(SRC_DUP);
            if (!strcmp(name, "jdown")) *held |= SRC_BIT(SRC_DDOWN);
            if (!strcmp(name, "jleft")) *held |= SRC_BIT(SRC_DLEFT);
            if (!strcmp(name, "jright")) *held |= SRC_BIT(SRC_DRIGHT);
        }
        const char* c = strchr(p, ',');
        if (!c) break;
        p = c + 1;
    }
}

// The save state buttons (fe_menu_host.cpp) are a button held with another (Back + RB by default), or one on its own.
// While a hold button is down the game doesn't see it, nor the buttons that go with it, nor Start / Back (the menu
// is Back + Start); when it's let go with nothing pressed alongside, the game gets a short press of it (Back alone
// still puts a coin in, Start alone still starts). A button that is a save state button on its own is the save
// state's only (the menu says so when it's chosen).
static uint64_t back_chords(int pl, uint64_t held) {
    static uint64_t prev[2], down[2], used[2], pulse_bits[2];
    static int pulse[2];
    const uint64_t newly = held & ~prev[pl];
    prev[pl] = held;
    uint64_t mask = 0;
    for (int s = 1; s < SRC_COUNT; s++) {
        const uint64_t h = SRC_BIT(s);
        uint64_t chord = 0;
        for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_btn[i] && g_b.ss_hold[i] == s) chord |= SRC_BIT(g_b.ss_btn[i]);
        if (!chord) continue;
        chord |= (SRC_BIT(SRC_START) | SRC_BIT(SRC_BACK)) & ~h;
        if (held & h) {
            if (!(down[pl] & h)) { down[pl] |= h; used[pl] &= ~h; }
            if (newly & chord) used[pl] |= h;
            mask |= chord | h;
        } else if (down[pl] & h) {
            down[pl] &= ~h;
            if (!(used[pl] & h)) { pulse_bits[pl] |= h; pulse[pl] = 3; }   // a few frames: the game counts the press
        }
    }
    for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_btn[i] && !g_b.ss_hold[i]) mask |= SRC_BIT(g_b.ss_btn[i]);
    held &= ~mask;
    if (pulse[pl] > 0) { pulse[pl]--; held |= pulse_bits[pl]; }
    else pulse_bits[pl] = 0;
    return held;
}

// A player's controller: its buttons, and any stick that is not switched off as the arcade stick.
static void pad_bits(const PadLayout& L, uint64_t held, const int16_t sx[2], const int16_t sy[2], bool* b) {
    for (int t = 0; t < FB_COUNT; t++) if (held & L.pad[t]) b[t] = true;
    for (int s = 0; s < 2; s++)
        if (L.stick[s] == ROLE_STICK) stick_bits(sx[s], sy[s], b);
}

// Coin + Start on the keyboard opens the menu (TRACKER 6h, as in ReFury: arcade cabinets, whose encoders send the
// game keys and no Esc or Tab). So the coin key reaches the game when it is let go (a few frames, as Back alone
// on a pad), unless Start came with it; Start goes through as usual, except while the coin key is down. When
// both are down menu_host takes the request, and the game sees neither until both are let go.
static bool g_menu_chord_request;
bool bind_take_menu_chord(void) { const bool r = g_menu_chord_request; g_menu_chord_request = false; return r; }
bool bind_key_coin_held(void) { return key(g_b.key[0][FB_COIN]) || key(g_b.key[1][FB_COIN]); }
static void coin_start_chord(int pl, bool* raw) {
    static bool coin_down[2], used[2], latched[2];
    static int pulse[2];
    const bool coin = raw[FB_COIN], start = raw[FB_START];
    raw[FB_COIN] = false;
    if (latched[pl]) {                                   // after the menu opened: nothing until both are let go
        if (!coin && !start) latched[pl] = false;
        raw[FB_START] = false;
        coin_down[pl] = coin;
        return;
    }
    if (coin && start) {
        g_menu_chord_request = latched[pl] = used[pl] = true;
        raw[FB_START] = false;
        coin_down[pl] = true;
        pulse[pl] = 0;
        return;
    }
    if (coin) { if (!coin_down[pl]) used[pl] = false; coin_down[pl] = true; raw[FB_START] = false; }
    else if (coin_down[pl]) { coin_down[pl] = false; if (!used[pl]) pulse[pl] = 3; }   // the game counts the press
    if (pulse[pl] > 0) { pulse[pl]--; raw[FB_COIN] = true; }
}

// Tests: in SAMS64_TEST_HOLD, "k1coin", "k2start" and the like hold that player's keyboard key for that control
// (before the Coin + Start check above, unlike the names test_hold takes).
static void test_key_hold(bool raw[2][FB_COUNT]) {
    static const char* spec = getenv("SAMS64_TEST_HOLD");
    if (!spec) return;
    const unsigned frame = hw_frame_number();
    for (const char* p = spec; *p;) {
        unsigned f0 = 0, f1 = 0;
        char name[16] = {0};
        if (sscanf(p, "%u-%u:k%15[a-z0-9]", &f0, &f1, name) == 3 && frame >= f0 && frame < f1 &&
            (name[0] == '1' || name[0] == '2'))
            for (int i = 0; i < FB_COUNT; i++) if (!strcmp(name + 1, k_fb_names[i])) raw[name[0] - '1'][i] = true;
        const char* c = strchr(p, ',');
        if (!c) break;
        p = c + 1;
    }
}

void fe_read_host(bool p[2][10], bool* service, bool* test) {
    if (!fe_window_active()) pad_poll();       // headless: nobody else polls the controllers
    *service = *test = false;
    bool blocked = fe_window_active() && menu_host_input_blocked();
    if (!blocked) {
        bool raw[2][FB_COUNT] = {};
        bool focused = fe_window_active() ? video_focused() : our_process_focused();
        if (focused) {
            for (int pl = 0; pl < 2; pl++)
                for (int i = 0; i < FB_COUNT; i++) raw[pl][i] = key(g_b.key[pl][i]);
            *service = key('9');
            *test = key(VK_F2);
        }
        test_key_hold(raw);
        for (int pl = 0; pl < 2; pl++) coin_start_chord(pl, raw[pl]);
        for (int pl = 0; pl < 2; pl++) {
            const PadRaw* pad = player_pad(pl);
            int16_t sx[2] = {pad ? pad->lx : (int16_t)0, pad ? pad->rx : (int16_t)0};
            int16_t sy[2] = {pad ? pad->ly : (int16_t)0, pad ? pad->ry : (int16_t)0};
            uint64_t held = pad ? back_chords(pl, held_sources(pad)) : 0;   // minus the save state buttons
            if (pl == 0) test_hold(raw[0], &sx[0], &sx[1], &held);
            pad_bits(layout(pl), held, sx, sy, raw[pl]);
            for (int i = 0; i < FB_COUNT; i++) p[pl][i] = raw[pl][i];
        }
    }
    if (g_test_pulse > 0) { g_test_pulse--; *test = true; }
}
