// BioShockVR. Copyright (c) 2026 scubasteve2365. MIT licence.
// Shared between the parts of the mod. All of it runs inside the game's 32-bit process.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <cstdint>

#define MOD_VERSION "1.0"

void Log(const char* fmt, ...);
extern wchar_t g_dir[MAX_PATH];   // the game's exe folder, ending in a backslash
extern uint8_t* g_base;           // the exe's load address
double NowMs();

// The HUD page can be taken apart: each part below can be hidden, or get a panel of its own next to the HUD's. A part that
// was not changed in the menu is drawn on the HUD page as always.
struct PartSettings { std::atomic<int> show{1}, size{100}, x{0}, y{0}, dist{100}; };   // percent, degrees and percent of the HUD's own distance
static const int kParts = 6;

struct Settings {
    // Saved in BioShockVR.ini, changed in the mod menu.
    std::atomic<int> resolution{100};  // percent of the size the headset recommends, each way
    std::atomic<int> hudMode{0};       // 0 Fixed: stands still in the room, 1 Follows Head
    std::atomic<int> aimMode{0};       // 0 traditional controls, 1 Head Aim
    std::atomic<int> flatPitch{0};     // 1 = decoupled pitch: the stick's pitch doesn't tilt the view
    std::atomic<int> worldScale{60};   // percent: 100 is life size by our measure (kUnitsPerMetre), lower makes the world smaller. 60 felt right in the headset
    std::atomic<int> snapTurn{0};      // Head Aim only: degrees per flick of the right stick, 0 = turn smoothly
    std::atomic<int> turnSpeed{80};    // percent of the game's own stick turning
    std::atomic<int> helmet{0};       // diving helmet: 0 = widened for two eyes, 1 = as in the flat game, 2 = hidden
    std::atomic<int> headBob{0};       // 0 = hold the camera still on the body while walking
    std::atomic<int> hudSize{100}, hudX{0}, hudY{0}, hudDist{200};        // percent of 50 degrees, degrees, degrees, centimetres
    PartSettings part[kParts];
    std::atomic<int> menuSize{100}, menuX{0}, menuY{-4}, menuDist{130};   // the same for the mod menu, on its own
    std::atomic<int> arrowUp{0}, arrowSide{0}, arrowDist{0};   // the 3D navigation arrow, from its built-in place (kArrowUp, kArrowDist): degrees up, degrees right, percent further
    std::atomic<int> viewFwd{0}, viewUp{0};   // centimetres the eyes stand in front of and above their normal place, which is kViewUp above the game's own camera
    std::atomic<int> shimmer{1};              // lab: 0 = the flash on items as the game draws it, 2 at start = our shader is never made
    float fakeLens[3] = {};                   // lab only, see MakeViews
    std::atomic<int> picture{0};       // hidden: 0 Auto by runtime, 1 projection layer, 2 quad layer
    std::atomic<int> controller{0};    // button names in the mod menu: 0 the pad in use, 1 Xbox, 2 PlayStation
    std::atomic<int> sound{2};         // the mod menu's sounds: 0 off, 1 low, 2 medium, 3 high
    std::atomic<int> edges{2};         // 0 the game's own setting, 1 the game's Antialiasing on, 2 the same and a mild sharpen
    std::atomic<int> graphics{0};      // set by the two settings buttons and put back at each start: 1 VR baseline, 2 best VR performance. 0: the player's own
    std::atomic<int> windowW{1920};    // hidden: width of the 16:9 window on the monitor, 0 leaves the window as the game makes it
    std::atomic<int> developer{0};     // hidden: 1 is for lab rows, none at the moment
    std::atomic<int> gpuTimer{0};      // hidden, lab: time the graphics card for the log
    std::atomic<int> guardThreads{0};  // hidden: Direct3D guards the game's device against two threads at once
    std::atomic<int> effectsOff{1};    // hidden: switch off the effects that disagree between the eyes, once per start
    std::atomic<int> knownHz{0};       // the headset's full rate, remembered so smoothing can't halve the game
    std::atomic<int> knownFor{0};      // the headset and runtime that rate belongs to, as a number made from their names
    // Lab switches, set by the command file while the game runs.
    std::atomic<int> fades{1};        // 0 leaves scripted fades on the HUD panel only
    std::atomic<int> bars{0};          // 1 draws the black bars of scripted scenes
    std::atomic<int> forceInline{1};   // draw on the game thread instead of the render thread
    std::atomic<int> stereo{1};        // 0 one picture, 1 both eyes per tick
    std::atomic<int> noHeadset{0};     // 1 = both eyes also without a headset
    std::atomic<int> test{0};          // stereo tests: 0 none, 1 both draws untouched (noise floor), 2 second draw through every hook with zero change
    std::atomic<int> view{1};          // apply head and eye offsets
    std::atomic<int> lens{1};          // 0 the game's own lens, 1 the headset's lens per eye
    std::atomic<int> hud{1};           // 1 = split the Flash HUD into its own image
    std::atomic<int> keepDrawing{1};   // keep drawing both eyes when another window has the focus
    std::atomic<int> monitor{1};       // 1 = the monitor shows a 16:9 picture with the HUD, 0 = the plain left eye
    std::atomic<int> trail{1};         // 0 = both eyes share the glow's trail, as without the mod
    std::atomic<int> guard{1};         // 0 = only log graphics hooks that got lost
    std::atomic<int> solidFlat{1};     // 0 = flat pictures keep the game's alpha on the panel, as before build 15
    std::atomic<int> sleeve{1}, reach{1};        // 0 = the sleeves end where the game's model ends
    std::atomic<int> noPanel{0};       // 1 = act as if the runtime gave no image for the HUD panel
    std::atomic<int> headLook{1};
    std::atomic<float> scale{125.f};   // game units per metre, set from worldScale
    std::atomic<float> ipd{0.064f};    // metres, used when there is no headset
    std::atomic<float> cap{-1.f};      // ticks per second, 0 = no cap, -1 = the headset's rate
    std::atomic<float> move[3];        // test camera offset: forward, right, up (game units)
    std::atomic<float> turn[3];        // test head turn: pitch, yaw, roll (degrees)
    std::atomic<float> fov[4];         // test lens: left, right, up, down (degrees), used when there is no headset
};
extern Settings g_set;
static const int kViewUp = 20;   // built-in eye height: centimetres above the game's own camera
static const int kArrowUp = 17, kArrowDist = 300;   // built-in place of the arrow: degrees above the game's own, percent of its distance
// The player's eyes are about 127 units above the floor (measured in the game), taken as 1.7 m.
static const float kUnitsPerMetre = 75.f;

struct EyeView {                      // one eye, in the recentred frame
    float pos[3] = {};                // metres: x right, y up, z back
    float rot[4] = {0, 0, 0, 1};      // xyzw
    float fov[4] = {};                // radians: left, right, up, down
    float room[7] = {};               // the pose as located: position, orientation
};
struct Views { bool valid = false; EyeView eye[2]; double period = 0; int64_t displayTime = 0; };

// What goes with a finished picture to the headset.
struct FrameInfo {
    bool flat = false;                // one flat picture on the panel, not a pair
    bool stretch = false;             // flat: the whole picture is a 16:9 page (loading screens), else its 16:9 middle is
    bool menu = false;                // a game menu is open: its panel stays in the room in every HUD mode
    bool cross = false;               // the crosshair stands in the world
    unsigned parts = 0;               // bit per HUD part that has a panel of its own in this picture
    float crossAt[3] = {};            // metres in the recentred frame: x right, y up, z back
};
static const float kCrossCut = 0.06f; // half of the square cut from the middle of the HUD page, as a part of its height
static const int kHudW = 2048, kHudH = 1152;
// Where each part stands on the HUD page, and where it is kept in the parts image (all in pixels of the page).
struct HudCell { int x, y, w, h, ax, ay; };
static const HudCell kCells[kParts] = {{64, 0, 768, 384, 0, 0}, {64, 832, 640, 320, 768, 0}, {1152, 0, 896, 656, 0, 384}, {320, 160, 1408, 608, 0, 1040}, {224, 720, 1600, 432, 0, 1648}, {1152, 656, 896, 496, 896, 384}};
static const int kPartsW = 2048, kPartsH = 2080;
inline bool PartHidden(int i) { return !g_set.part[i].show; }
inline bool PartOwn(int i) { auto& p = g_set.part[i]; return p.show && (p.size != 100 || p.x || p.y || p.dist != 100); }

// ---------------- sigs.cpp ----------------
bool SigsScan();                                   // true when the exe is the known build
uint8_t* Sig(const char* name);                    // address, or null when it did not match exactly once
uint8_t* SigNow(const char* name);                 // the same, looked up at once: for use before SigsScan

// ---------------- stream.cpp ----------------
void StreamRaise();                                // lets the game stream textures up to 4096 pixels

// ---------------- engine.cpp ----------------
bool EngineInit();
void EngineStats(double seconds);
void EngineCommand(const char* cmd, const char* args);
extern std::atomic<uint32_t> g_tick;               // counts gameplay ticks; both eyes of a pair carry the same number

// ---------------- picture.cpp ----------------
void PictureAttach(IDXGISwapChain* swap);          // hooks the swap chain and context once
void PictureBeginEye(int eye);                     // 0, 1, or -1 for one picture. Eye 0's Present is held back
void PictureShimmer(float x, float w, float one);   // this eye's correction for the flash that sweeps over items
void PictureEndTick(bool pair, const Views& used, const FrameInfo& info);
void PictureHud(bool inside, bool film = false);                      // between begin_display and end_display
bool PictureHasPart(int part);                       // drawn into its own piece this eye
bool PictureSheet(bool on);                          // what Flash draws next only darkens what the HUD image already shows
bool PictureOverEyes(bool on);                       // what Flash draws next goes over the eye instead of the HUD image
bool PicturePart(int part);                          // what Flash draws next belongs to this part, -1 = to the page; false when it can't be split
void PictureLoadingPage();                         // a Flash page was drawn outside the game's own Draw (loading screen)
void PictureStats(double seconds);
void PictureDump(const char* path);                // saves the next tick: <path>_L.bmp, _R.bmp, _hud.bmp
void PictureTraceDraws();   // lab only
void PictureSnapshot(const char* name);            // both eyes and the HUD of the next tick as JPG in vrlab_snaps
void PictureSize(int* w, int* h);
extern std::atomic<uint32_t> g_presentUs, g_copyUs; // since the last stats line

// ---------------- window.cpp ----------------
void WindowInit();                                 // before the game starts: makes the window and picture eye size
void WindowHooks(bool minhook);                    // keeps the game in the display mode the eye-size picture needs
void WindowKeys(HWND game);                        // the mod menu can keep keys and mouse from the game; the window becomes 1920x1080

// ---------------- monitor.cpp ----------------
bool MonitorDraw(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, ID3D11Texture2D* eye, ID3D11Texture2D* hud, ID3D11Texture2D* parts, unsigned mask);

// ---------------- settings.cpp ----------------
void SettingsLoad();
void SettingsSave();
void GraphicsLoad(int preset);   // 1 VR baseline, 2 best VR performance; happens at the next drawn picture
void SettingsScale();                              // worldScale into units per metre

// ---------------- menu.cpp ----------------
void MenuStart();
void InputStart();   // after EngineInit, which starts MinHook
bool PadFromOther(void* state); void PadHookTest();
bool MenuBlocksGame();                             // the game gets no pad, key or mouse input now
bool PadLook(DWORD user, unsigned buttons, short rightX);   // engine.cpp: what the right stick does; true = snap turn is on, the game gets no sideways turn
DWORD PadRead(DWORD user, void* state);            // proxy.cpp: the real pad, whatever the menu does
// ---------------- sound.cpp ----------------
enum class Sound { Move, Change, Tab, Open, Close, Refuse };
void MenuSound(Sound which);
// ---------------- pad.cpp: PlayStation pads ----------------
void PadStart();
void PadFeed(const char* file);                    // lab: plays made-up PlayStation reports into the reader
bool PadUsed(const void* gamepad);                 // something is pressed or pushed
void PadXboxSeen(const void* gamepad);             // an Xbox pad said this
bool PadPlayStation(void* state);                  // the PlayStation pad as an Xbox pad's state; false when there is none
bool PadHasPlayStation();
void PadRumble(unsigned low, unsigned high);
bool PadNamesPlayStation();                        // which button names the mod menu shows
struct MenuRow { char label[40]; char value[48]; bool button; };
struct MenuSnapshot {
    bool open = false, problem = false;
    int tab = 0, tabs = 0, row = 0, rows = 0;
    char tabName[5][24]; MenuRow r[10]; char explain[900], hint[160], readout[160];
};
void MenuGet(MenuSnapshot* out);
bool PictureUp();   // the game has shown its first picture
void MenuShot(const char* path);                    // lab: saves the next menu picture as a .bmp
ID3D11ShaderResourceView* MenuDraw(ID3D11Device* dev, ID3D11DeviceContext* ctx, bool srgb, const MenuSnapshot& m);   // menudraw.cpp, XR thread
static const int kMenuW = 1400, kMenuH = 990;

// ---------------- runtime.cpp ----------------
void RuntimeCheck(); bool RuntimeUseSteamVr();
void RuntimeLayers(); bool RuntimeWithoutLayers();
void RuntimeExplain(int error, bool noLoader, char* out, size_t n);
bool MonitorMessage(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer);   // monitor.cpp: "VR did not start" over the flat picture

// ---------------- xr.cpp ----------------
void XrStart();                                    // starts the OpenXR thread once
bool XrWaitSize(int* w, int* h, int ms);           // the eye size the headset recommends; false when VR didn't start
void XrGameSize(int w, int h);                     // the size the game draws; the session starts when it is known
int XrState();                                     // 0 off, 1 starting, 2 running, 3 failed, 4 stopped
bool XrSized();   // the headset's eye size was known, so the game draws in it
const char* XrProblem(); const char* XrProblemText(); const char* XrRuntime(); const char* XrHeadset();
bool XrOnVirtualDesktop();
bool XrViews(Views* out);
void XrRecenter(const char* why);
void XrLabHead(float yaw); void XrPanelAlpha(int seconds);   // lab only
void XrSubmit(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* const tex[4], const Views& used, const FrameInfo& info);
void XrStats(double seconds);
double XrPeriod();
double XrBeat();
bool XrLate();
