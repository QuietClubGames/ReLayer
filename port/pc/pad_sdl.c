/*
 * Controllers through SDL2 (SDL2.dll next to the exe, which Setup installs). SDL's game-controller layer knows
 * thousands of pads and adapters and where their buttons are: its built-in list plus gamecontrollerdb.txt next
 * to the exe (the community SDL_GameControllerDB). Xbox, PlayStation, Switch, 8BitDo, the Mayflash Saturn adapter,
 * Retro-Bit Genesis pads, arcade sticks... Each is presented in the Xbox layout, so the mapping (pad_map.c) and
 * the menu work unchanged. A Saturn or Mega Drive pad comes out as X Y Z = X Y RB and A B C = A B RT, which is
 * exactly the cabinet's two rows of three buttons.
 *
 * A device SDL has no entry for waits until one of its buttons is pressed and only then becomes a player's
 * controller, with a plain layout (buttons 1-10 as A B X Y LB RB Back Start LS RS, the hat as the D-pad, the
 * first two axes as the stick) that the player can remap: some keyboards (Keychron's, for one) also present a
 * gamepad with 16 buttons and 6 axes, which would otherwise take player 1 ahead of a real pad.
 *
 * SDL is loaded at run time: without SDL2.dll the game reads Xbox controllers through XInput (pad_xinput.c).
 * Only the SDL2 functions needed are declared here (SDL2's stable C ABI), so the build needs no SDL headers.
 * The same approach as ReFury, ReBuriki and ReSho 64.
 */
#include "pad.h"
#include "../core/log.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef struct { uint8_t data[16]; } SdlGuid;
typedef void SdlCtrl, SdlJoy, SdlRW;
enum { SDL_INIT_GAMECONTROLLER_ = 0x2000, SDL_IGNORE_ = 0 };
enum { B_A, B_B, B_X, B_Y, B_BACK, B_GUIDE, B_START, B_LS, B_RS, B_LB, B_RB, B_UP, B_DOWN, B_LEFT, B_RIGHT };
enum { AX_LX, AX_LY, AX_RX, AX_RY, AX_LT, AX_RT };

static int (*sdl_Init)(uint32_t);
static int (*sdl_SetHint)(const char *, const char *);
static SdlRW *(*sdl_RWFromFile)(const char *, const char *);
static int (*sdl_AddMappingsFromRW)(SdlRW *, int);
static int (*sdl_AddMapping)(const char *);
static int (*sdl_NumJoysticks)(void);
static int (*sdl_IsGameController)(int);
static SdlGuid (*sdl_JoystickGetDeviceGUID)(int);
static void (*sdl_JoystickGetGUIDString)(SdlGuid, char *, int);
static int32_t (*sdl_JoystickGetDeviceInstanceID)(int);
static const char *(*sdl_JoystickNameForIndex)(int);
static SdlCtrl *(*sdl_ControllerOpen)(int);
static void (*sdl_ControllerClose)(SdlCtrl *);
static int (*sdl_ControllerGetAttached)(SdlCtrl *);
static const char *(*sdl_ControllerName)(SdlCtrl *);
static uint8_t (*sdl_ControllerGetButton)(SdlCtrl *, int);
static int16_t (*sdl_ControllerGetAxis)(SdlCtrl *, int);
static void (*sdl_ControllerUpdate)(void);
static int (*sdl_ControllerEventState)(int);
static int (*sdl_JoystickEventState)(int);
static const char *(*sdl_GetError)(void);
static SdlJoy *(*sdl_JoystickOpen)(int);
static void (*sdl_JoystickClose)(SdlJoy *);
static int (*sdl_JoystickNumButtons)(SdlJoy *);
static uint8_t (*sdl_JoystickGetButton)(SdlJoy *, int);
static int (*sdl_JoystickNumHats)(SdlJoy *);
static uint8_t (*sdl_JoystickGetHat)(SdlJoy *, int);
static int32_t (*sdl_JoystickInstanceID)(SdlJoy *);
static int (*sdl_JoystickGetAttached)(SdlJoy *);

#define NPAD 4
static SdlCtrl *g_pad[NPAD];
static int32_t g_id[NPAD] = {-1, -1, -1, -1};
static char g_name[NPAD][64];
static SdlJoy *g_waiting[8];          /* devices not in SDL's list, until a button on them is pressed */

static void exe_folder(char *out, size_t n) {
    DWORD len = GetModuleFileNameA(NULL, out, (DWORD)n);
    while (len > 0 && out[len - 1] != '\\' && out[len - 1] != '/') len--;
    out[len] = 0;
}

int sdl_pad_init(void) {
    char dir[MAX_PATH], path[MAX_PATH + 32];
    exe_folder(dir, sizeof dir);
    snprintf(path, sizeof path, "%sSDL2.dll", dir);
    HMODULE h = LoadLibraryA(path);
    if (!h) return 0;
    int ok = 1;
#define GET(fn, name) do { *(FARPROC *)&fn = GetProcAddress(h, name); if (!fn) ok = 0; } while (0)
    GET(sdl_Init, "SDL_Init");
    GET(sdl_SetHint, "SDL_SetHint");
    GET(sdl_RWFromFile, "SDL_RWFromFile");
    GET(sdl_AddMappingsFromRW, "SDL_GameControllerAddMappingsFromRW");
    GET(sdl_AddMapping, "SDL_GameControllerAddMapping");
    GET(sdl_NumJoysticks, "SDL_NumJoysticks");
    GET(sdl_IsGameController, "SDL_IsGameController");
    GET(sdl_JoystickGetDeviceGUID, "SDL_JoystickGetDeviceGUID");
    GET(sdl_JoystickGetGUIDString, "SDL_JoystickGetGUIDString");
    GET(sdl_JoystickGetDeviceInstanceID, "SDL_JoystickGetDeviceInstanceID");
    GET(sdl_JoystickNameForIndex, "SDL_JoystickNameForIndex");
    GET(sdl_ControllerOpen, "SDL_GameControllerOpen");
    GET(sdl_ControllerClose, "SDL_GameControllerClose");
    GET(sdl_ControllerGetAttached, "SDL_GameControllerGetAttached");
    GET(sdl_ControllerName, "SDL_GameControllerName");
    GET(sdl_ControllerGetButton, "SDL_GameControllerGetButton");
    GET(sdl_ControllerGetAxis, "SDL_GameControllerGetAxis");
    GET(sdl_ControllerUpdate, "SDL_GameControllerUpdate");
    GET(sdl_ControllerEventState, "SDL_GameControllerEventState");
    GET(sdl_JoystickEventState, "SDL_JoystickEventState");
    GET(sdl_GetError, "SDL_GetError");
    GET(sdl_JoystickOpen, "SDL_JoystickOpen");
    GET(sdl_JoystickClose, "SDL_JoystickClose");
    GET(sdl_JoystickNumButtons, "SDL_JoystickNumButtons");
    GET(sdl_JoystickGetButton, "SDL_JoystickGetButton");
    GET(sdl_JoystickNumHats, "SDL_JoystickNumHats");
    GET(sdl_JoystickGetHat, "SDL_JoystickGetHat");
    GET(sdl_JoystickInstanceID, "SDL_JoystickInstanceID");
    GET(sdl_JoystickGetAttached, "SDL_JoystickGetAttached");
#undef GET
    if (!ok) { rt_log("pad: SDL2.dll is missing functions; Xbox controllers only"); return 0; }
    /* read the controllers whether or not the window has focus (as XInput does), and not through SDL's event
     * queue (nothing here empties it): their state is read each frame instead */
    sdl_SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    if (sdl_Init(SDL_INIT_GAMECONTROLLER_) != 0) {
        rt_log("pad: SDL could not start its controller support (%s); Xbox controllers only", sdl_GetError());
        return 0;
    }
    sdl_ControllerEventState(SDL_IGNORE_);
    sdl_JoystickEventState(SDL_IGNORE_);
    snprintf(path, sizeof path, "%sgamecontrollerdb.txt", dir);
    SdlRW *rw = sdl_RWFromFile(path, "rb");
    if (rw) rt_log("pad: controller list: %d entries from gamecontrollerdb.txt", sdl_AddMappingsFromRW(rw, 1));
    else rt_log("pad: no gamecontrollerdb.txt next to the game; SDL's built-in controller list only");
    rt_log("pad: controllers through SDL");
    return 1;
}

/* A newly found controller: opened as a game controller (with the plain layout if SDL has no entry for it). */
static void open_pad(int index) {
    int slot = -1;
    for (int i = 0; i < NPAD; i++) if (!g_pad[i]) { slot = i; break; }
    if (slot < 0) return;
    if (!sdl_IsGameController(index)) {
        char guid[40] = {0}, map[400];
        sdl_JoystickGetGUIDString(sdl_JoystickGetDeviceGUID(index), guid, sizeof guid);
        const char *name = sdl_JoystickNameForIndex(index);
        snprintf(map, sizeof map, "%s,%s,a:b0,b:b1,x:b2,y:b3,leftshoulder:b4,rightshoulder:b5,back:b6,start:b7,"
                 "leftstick:b8,rightstick:b9,dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,leftx:a0,lefty:a1,",
                 guid, name && *name ? name : "Controller");
        sdl_AddMapping(map);
        rt_log("pad: %s (%s) is not in the controller list; a button was pressed on it, so it is a controller now, "
               "with the plain layout (remap it on the Controls page)", name ? name : "a device", guid);
    }
    SdlCtrl *c = sdl_ControllerOpen(index);
    if (!c) return;
    g_pad[slot] = c;
    g_id[slot] = sdl_JoystickGetDeviceInstanceID(index);
    const char *name = sdl_ControllerName(c);
    snprintf(g_name[slot], sizeof g_name[slot], "%s", name && *name ? name : "Controller");
    rt_log("pad: SDL controller %d connected: %s", slot, g_name[slot]);
}

static int16_t neg(int16_t v) { return (int16_t)(v == -32768 ? 32767 : -v); }   /* SDL: down is +; XInput: up */

void sdl_pad_poll(PadRaw out[4]) {
    sdl_ControllerUpdate();                       /* also notices controllers plugged in or taken out */
    for (int i = 0; i < NPAD; i++)
        if (g_pad[i] && !sdl_ControllerGetAttached(g_pad[i])) {
            rt_log("pad: SDL controller %d disconnected: %s", i, g_name[i]);
            sdl_ControllerClose(g_pad[i]);
            g_pad[i] = NULL;
            g_id[i] = -1;
            g_name[i][0] = 0;
        }
    static int look;
    if (look-- <= 0) {                            /* new ones: about twice a second */
        look = 30;
        int n = sdl_NumJoysticks();
        for (int j = 0; j < n; j++) {
            int32_t id = sdl_JoystickGetDeviceInstanceID(j);
            int known = 0;
            for (int i = 0; i < NPAD; i++) known |= g_id[i] == id;
            for (int w = 0; w < 8; w++) known |= g_waiting[w] && sdl_JoystickInstanceID(g_waiting[w]) == id;
            if (known) continue;
            if (sdl_IsGameController(j)) { open_pad(j); continue; }
            for (int w = 0; w < 8; w++)
                if (!g_waiting[w]) {
                    g_waiting[w] = sdl_JoystickOpen(j);
                    const char *name = sdl_JoystickNameForIndex(j);
                    rt_log("pad: %s is not in the controller list; it becomes a controller when one of its buttons "
                           "is pressed", name ? name : "a device");
                    break;
                }
        }
    }
    /* a waiting device whose button is pressed: now a controller (with the plain layout) */
    for (int w = 0; w < 8; w++) {
        SdlJoy *j = g_waiting[w];
        if (!j) continue;
        if (!sdl_JoystickGetAttached(j)) { sdl_JoystickClose(j); g_waiting[w] = NULL; continue; }
        int pressed = 0;
        for (int b = 0, nb = sdl_JoystickNumButtons(j); b < nb && !pressed; b++) pressed = sdl_JoystickGetButton(j, b) != 0;
        for (int hh = 0, nh = sdl_JoystickNumHats(j); hh < nh && !pressed; hh++) pressed = sdl_JoystickGetHat(j, hh) != 0;
        if (!pressed) continue;
        int32_t id = sdl_JoystickInstanceID(j);
        sdl_JoystickClose(j);
        g_waiting[w] = NULL;
        for (int k = 0, n = sdl_NumJoysticks(); k < n; k++)
            if (sdl_JoystickGetDeviceInstanceID(k) == id) { open_pad(k); break; }
    }
    static const struct { int b; uint16_t bit; } k_map[] = {
        {B_A, 0x1000}, {B_B, 0x2000}, {B_X, 0x4000}, {B_Y, 0x8000}, {B_BACK, 0x0020}, {B_START, 0x0010},
        {B_LS, 0x0040}, {B_RS, 0x0080}, {B_LB, 0x0100}, {B_RB, 0x0200},
        {B_UP, 0x0001}, {B_DOWN, 0x0002}, {B_LEFT, 0x0004}, {B_RIGHT, 0x0008},
    };
    for (int i = 0; i < NPAD; i++) {
        PadRaw *p = &out[i];
        SdlCtrl *c = g_pad[i];
        memset(p, 0, sizeof *p);
        if (!c) continue;
        p->connected = 1;
        for (unsigned m = 0; m < sizeof k_map / sizeof k_map[0]; m++)
            if (sdl_ControllerGetButton(c, k_map[m].b)) p->buttons |= k_map[m].bit;
        p->lx = sdl_ControllerGetAxis(c, AX_LX);
        p->ly = neg(sdl_ControllerGetAxis(c, AX_LY));
        int lt = sdl_ControllerGetAxis(c, AX_LT), rt = sdl_ControllerGetAxis(c, AX_RT);
        p->lt = (uint8_t)((lt > 0 ? lt : 0) >> 7);
        p->rt = (uint8_t)((rt > 0 ? rt : 0) >> 7);
    }
}

const char *sdl_pad_name(int slot) { return (slot >= 0 && slot < NPAD && g_pad[slot]) ? g_name[slot] : NULL; }
