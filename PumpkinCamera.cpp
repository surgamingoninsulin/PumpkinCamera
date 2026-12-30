// PumpkinCamera - first-person camera for Pumpkin Days (PumpkinLoader C++ mod).
//
// V (camera.ini) toggles first person. In first person the mouse looks around (cursor hidden);
// hold Left Alt to get the cursor back (menus, clicking things). Console: fp, fpinfo
//
// How it works: the player's camera hangs on a SpringArm 400 units behind the character.
// First person sets that arm to length 0 at eye height, makes it follow the controller's
// rotation (so it can look up / down), hides the character's own meshes for the local
// view only (SetOwnerNoSee - other players still see you) and turns mouse movement into
// controller yaw / pitch. Everything is restored when you switch back.
#include <PumpkinLoader/PLHelpers.hpp>

#include <vector>

namespace {
constexpr const char* kName = "PumpkinCamera";
const PL_API* api = nullptr;

struct Config {
    int fpKey = 'V';
    int freeCursorKey = VK_LMENU;
    float sensitivity = 0.15f;  // degrees per pixel
    float eyeHeight = 0.0f;     // 0 = use the character's BaseEyeHeight
    float forward = 12.0f;      // camera forward offset (keeps it in front of the face)
    float fov = 90.0f;
    int invertY = 0;
    int disableTurnKeys = 1;
    int lookKey = VK_RBUTTON;   // hold to turn the camera with the mouse while standing still
    int lookWhileMoving = 1;    // W / S held: the mouse turns the camera too
    int forwardKey = 'W', backKey = 'S';    // A/D turn the character in this game; off in first person (mouse turns)
} cfg;

// ---- first-person state ----
bool g_fp = false;          // wanted
PL_Object* g_fpChar = nullptr;  // character currently in first person (null = not applied)
int32_t g_fpCharIndex = -1;     // its object index, to see if it still exists
bool g_savedValid = false;      // g_saved holds the real third-person values
struct Saved {
    float armLength = 400.0f;
    pl::Vec3 socket{}, target{};
    bool collision = true, usePawnRot = false, lag = false, rotLag = false;
    float fov = 90.0f;
    bool cursor = true;
} g_saved;
std::vector<PL_Object*> g_hidden;  // components we set OwnerNoSee on
bool g_lookPrimed = false;
bool g_cursorForced = false;

// Menu detection: the game switches the input mode to UI when a menu opens, and/or blocks movement.
bool g_uiInputMode = false;
bool g_menuOpen = false;

// A/D: the game's keyboard "Turn Left/Right" input axis turns the character (there is no keyboard
// strafe). In first person only the mouse turns: the axis value, and the value of the character's
// own turn functions it calls, are set to 0 before the Blueprint uses them. W/S keep working.
constexpr const char* kCharBP = "/Game/Blueprints/Main_Character/Main_Character_BP.Main_Character_BP_C:";
const char* const kTurnFns[] = {
    "InpAxisEvt_Turn Left/Right_K2Node_InputAxisEvent_1544",  // keyboard turn axis (A/D)
    "SimulatePlayerTurn",
    "SimulatePlayerTurnIgnoreTurnEnabled",
};
bool g_turnBlockedLogged = false;
int OnTurn(void* user, PL_Object*, PL_Object* fn, void* params) {
    if (!cfg.disableTurnKeys || !g_fp || !g_fpChar || !params) return 0;
    const int off = api->GetParamOffset(fn, user ? "AxisValue" : "Value");
    if (off < 0) return 0;
    float* v = reinterpret_cast<float*>(static_cast<char*>(params) + off);
    if (*v != 0.0f && !g_turnBlockedLogged) {
        g_turnBlockedLogged = true;
        pl::Logf(kName, "first person: A/D turning blocked (only the mouse turns)");
    }
    *v = 0.0f;
    return 0;
}

int OnUiOnly(void*, PL_Object*, PL_Object*, void*) {
    if (!g_uiInputMode) pl::Logf(kName, "input mode: UI only (menu)");
    g_uiInputMode = true;
    return 0;
}
// Pumpkin Days uses "game and UI" for normal play (set when a save loads), so only
// "UI only" counts as a menu.
int OnGameAndUi(void*, PL_Object*, PL_Object*, void*) {
    if (g_uiInputMode) pl::Logf(kName, "input mode: game and UI");
    g_uiInputMode = false;
    return 0;
}
int OnGameOnly(void*, PL_Object*, PL_Object*, void*) {
    if (g_uiInputMode) pl::Logf(kName, "input mode: game only");
    g_uiInputMode = false;
    return 0;
}

bool MoveInputIgnored() {
    PL_Object* pc = pl::LocalController();
    if (!pc) return false;
    pl::Call c(pl::Fn("/Script/Engine.PlayerController:IsMoveInputIgnored"));
    return c ? c.Run(pc).Get<bool>("ReturnValue") : false;
}

bool MenuOpen() {
    const bool open = g_uiInputMode || MoveInputIgnored();
    if (open != g_menuOpen) {
        g_menuOpen = open;
        pl::Logf(kName, open ? "menu open: mouse look paused" : "menu closed: mouse look on");
    }
    return open;
}

void Say(const char* text) {
    pl::Logf(kName, "%s", text);
    api->ChatPrint((std::string("[Camera] ") + text).c_str());
}

PL_Object* Arm(PL_Object* ch) { return pl::ObjField(ch, "SpringArm"); }
PL_Object* Cam(PL_Object* ch) { return pl::ObjField(ch, "Camera"); }

pl::Vec3 CompLocation(PL_Object* comp) {
    pl::Call c(pl::Fn("/Script/Engine.SceneComponent:K2_GetComponentLocation"));
    return c.Run(comp).Get<pl::Vec3>("ReturnValue");
}
pl::Vec3 ActorLocation(PL_Object* actor) {
    pl::Call c(pl::Fn("/Script/Engine.Actor:K2_GetActorLocation"));
    return c.Run(actor).Get<pl::Vec3>("ReturnValue");
}

void SetOwnerNoSee(PL_Object* comp, bool v) {
    pl::Call c(pl::Fn("/Script/Engine.PrimitiveComponent:SetOwnerNoSee"));
    c.Set<bool>("bNewOwnerNoSee", v).Run(comp);
}

// All primitive components (meshes) owned by the character: body, head, hair, clothes, held tools.
void HideBody(PL_Object* ch) {
    g_hidden.clear();
    PL_Object* fnNoSee = pl::Fn("/Script/Engine.PrimitiveComponent:SetOwnerNoSee");
    if (!fnNoSee) return;
    const int32_t n = api->ObjectCount();
    for (int32_t i = 0; i < n; ++i) {
        PL_Object* o = api->ObjectAt(i);
        if (!o || pl::OuterOf(o) != ch) continue;
        if (!api->FindFunction(o, "SetOwnerNoSee")) continue;  // not a PrimitiveComponent
        if (pl::GetBool(o, "bOwnerNoSee")) continue;           // already hidden by the game
        SetOwnerNoSee(o, true);
        g_hidden.push_back(o);
    }
}

void ShowBody() {
    for (PL_Object* o : g_hidden) SetOwnerNoSee(o, false);
    g_hidden.clear();
}

void SetCursor(bool show) {
    PL_Object* pc = pl::LocalController();
    if (!pc) return;
    pl::SetBool(pc, "bShowMouseCursor", show);
}

void ApplyFirstPerson(PL_Object* ch) {
    PL_Object* arm = Arm(ch);
    PL_Object* cam = Cam(ch);
    if (!arm || !cam) {
        Say("first person: could not find the player's camera");
        g_fp = false;
        return;
    }
    float* len = pl::Field<float>(arm, "TargetArmLength");
    pl::Vec3* socket = pl::Field<pl::Vec3>(arm, "SocketOffset");
    pl::Vec3* target = pl::Field<pl::Vec3>(arm, "TargetOffset");
    float* fov = pl::Field<float>(cam, "FieldOfView");
    if (!len || !socket || !target) {
        Say("first person: camera arm fields not found");
        g_fp = false;
        return;
    }
    if (!g_savedValid) {  // keep the real third-person values if a restore was missed
    g_saved.armLength = *len;
    g_saved.socket = *socket;
    g_saved.target = *target;
    g_saved.collision = pl::GetBool(arm, "bDoCollisionTest", true);
    g_saved.usePawnRot = pl::GetBool(arm, "bUsePawnControlRotation");
    g_saved.lag = pl::GetBool(arm, "bEnableCameraLag");
    g_saved.rotLag = pl::GetBool(arm, "bEnableCameraRotationLag");
    if (fov) g_saved.fov = *fov;
    if (PL_Object* pc = pl::LocalController()) g_saved.cursor = pl::GetBool(pc, "bShowMouseCursor", true);
    g_savedValid = true;
    }

    // Eye height above the arm's origin
    float eye = cfg.eyeHeight;
    if (eye <= 0.0f) {
        float* base = pl::Field<float>(ch, "BaseEyeHeight");
        eye = base ? *base : 64.0f;
    }
    pl::Vec3 armPos = CompLocation(arm), actorPos = ActorLocation(ch);
    float z = (actorPos.z + eye) - armPos.z;
    pl::Logf(kName, "first person: arm length %.0f, arm z %.1f, actor z %.1f, eye %.1f -> offset %.1f",
             *len, armPos.z, actorPos.z, eye, z);

    pl::SetBool(arm, "bDoCollisionTest", false);
    pl::SetBool(arm, "bUsePawnControlRotation", true);
    pl::SetBool(arm, "bEnableCameraLag", false);
    pl::SetBool(arm, "bEnableCameraRotationLag", false);
    *target = pl::Vec3{0.0f, 0.0f, z};
    *socket = pl::Vec3{cfg.forward, 0.0f, 0.0f};
    *len = 0.0f;
    if (fov) *fov = cfg.fov;
    if (g_hidden.empty()) HideBody(ch);  // still hidden from before: keep that list
    g_fpChar = ch;
    g_fpCharIndex = pl::IndexOf(ch);
    g_lookPrimed = false;
    pl::Logf(kName, "first person on (%zu meshes hidden)", g_hidden.size());
}

void RestoreThirdPerson(PL_Object* ch) {
    if (ch && ch == g_fpChar) {
        if (PL_Object* arm = Arm(ch)) {
            if (float* len = pl::Field<float>(arm, "TargetArmLength")) *len = g_saved.armLength;
            if (auto* s = pl::Field<pl::Vec3>(arm, "SocketOffset")) *s = g_saved.socket;
            if (auto* t = pl::Field<pl::Vec3>(arm, "TargetOffset")) *t = g_saved.target;
            pl::SetBool(arm, "bDoCollisionTest", g_saved.collision);
            pl::SetBool(arm, "bUsePawnControlRotation", g_saved.usePawnRot);
            pl::SetBool(arm, "bEnableCameraLag", g_saved.lag);
            pl::SetBool(arm, "bEnableCameraRotationLag", g_saved.rotLag);
        }
        if (PL_Object* cam = Cam(ch))
            if (float* fov = pl::Field<float>(cam, "FieldOfView")) *fov = g_saved.fov;
        ShowBody();
        g_savedValid = false;
        // Level the view again (third person ignores pitch, but keep the controller tidy)
        if (PL_Object* pc = pl::LocalController()) {
            pl::Call get(pl::Fn("/Script/Engine.Controller:GetControlRotation"));
            pl::Rot3 r = get.Run(pc).Get<pl::Rot3>("ReturnValue");
            r.pitch = 0.0f;
            pl::Call set(pl::Fn("/Script/Engine.Controller:SetControlRotation"));
            set.Set<pl::Rot3>("NewRotation", r).Run(pc);
        }
    } else {
        g_hidden.clear();  // character is gone (level change): nothing to restore
        g_savedValid = false;
    }
    if (g_cursorForced) {
        SetCursor(g_saved.cursor);
        g_cursorForced = false;
    }
    g_fpChar = nullptr;
    g_fpCharIndex = -1;
}

// Mouse look: read how far the cursor moved from the window centre, then put it back.
// Only while the right mouse button is held or the player walks (W / S); standing still with no
// button held shows the cursor and the camera stays put.
bool LookWanted() {
    if (pl::KeyHeld(cfg.lookKey)) return true;
    return cfg.lookWhileMoving && (pl::KeyHeld(cfg.forwardKey) || pl::KeyHeld(cfg.backKey));
}
void MouseLook(PL_Object* ch) {
    const bool free = !LookWanted() || pl::KeyHeld(cfg.freeCursorKey) || MenuOpen();
    if (!pl::GameFocused() || free) {
        if (g_cursorForced) {
            SetCursor(true);
            g_cursorForced = false;
        }
        g_lookPrimed = false;
        return;
    }
    HWND wnd = GetForegroundWindow();
    RECT rc;
    if (!GetClientRect(wnd, &rc)) return;
    POINT center{(rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2};
    ClientToScreen(wnd, &center);
    POINT cur;
    GetCursorPos(&cur);
    SetCursorPos(center.x, center.y);
    SetCursor(false);
    g_cursorForced = true;
    if (!g_lookPrimed) {  // first frame: just centre the cursor
        g_lookPrimed = true;
        return;
    }
    const float dx = static_cast<float>(cur.x - center.x), dy = static_cast<float>(cur.y - center.y);
    if (dx == 0.0f && dy == 0.0f) return;
    PL_Object* pc = pl::LocalController();
    if (!pc) return;
    pl::Call get(pl::Fn("/Script/Engine.Controller:GetControlRotation"));
    pl::Rot3 r = get.Run(pc).Get<pl::Rot3>("ReturnValue");
    float pitch = r.pitch > 180.0f ? r.pitch - 360.0f : r.pitch;
    pitch += (cfg.invertY ? dy : -dy) * cfg.sensitivity;
    if (pitch > 85.0f) pitch = 85.0f;
    if (pitch < -85.0f) pitch = -85.0f;
    r.pitch = pitch;
    r.yaw += dx * cfg.sensitivity;
    pl::Call set(pl::Fn("/Script/Engine.Controller:SetControlRotation"));
    set.Set<pl::Rot3>("NewRotation", r).Run(pc);
    (void)ch;
}

void ToggleFp() {
    g_fp = !g_fp;
    Say(g_fp ? "First person ON (hold the right mouse button or walk to look around)" : "First person OFF");
}

void OnTick(void*, float) {
    if (pl::KeyPressed(cfg.fpKey)) ToggleFp();
    PL_Object* ch = pl::LocalCharacter();

    // No character for a moment (loading, a cutscene, an animation): keep everything as it is.
    if (!ch) return;
    if (g_fpChar && (!g_fp || ch != g_fpChar)) {
        const bool alive = g_fpCharIndex >= 0 && api->ObjectAt(g_fpCharIndex) == g_fpChar;
        RestoreThirdPerson(alive ? g_fpChar : nullptr);
    }
    if (g_fp && !g_fpChar) ApplyFirstPerson(ch);
    if (g_fp && g_fpChar) {
        // The game may change the arm (zoom); keep it at zero length
        if (PL_Object* arm = Arm(ch))
            if (float* len = pl::Field<float>(arm, "TargetArmLength"))
                if (*len != 0.0f) *len = 0.0f;
        MouseLook(ch);
    }
}

void CmdFp(void*, const char*) { ToggleFp(); }

void CmdInfo(void*, const char*) {
    PL_Object* ch = pl::LocalCharacter();
    if (!ch) {
        pl::Logf(kName, "no character (load a save first)");
        return;
    }
    PL_Object* arm = Arm(ch);
    PL_Object* cam = Cam(ch);
    pl::Vec3 a = ActorLocation(ch), s = arm ? CompLocation(arm) : pl::Vec3{};
    float* len = pl::Field<float>(arm, "TargetArmLength");
    float* eye = pl::Field<float>(ch, "BaseEyeHeight");
    float* fov = pl::Field<float>(cam, "FieldOfView");
    pl::Logf(kName, "actor (%.0f %.0f %.0f), arm (%.0f %.0f %.0f) length %.0f, usePawnRot %d, eye %.1f, fov %.0f",
             a.x, a.y, a.z, s.x, s.y, s.z, len ? *len : -1.0f, pl::GetBool(arm, "bUsePawnControlRotation"),
             eye ? *eye : -1.0f, fov ? *fov : -1.0f);
}
}  // namespace

extern "C" __declspec(dllexport) int PL_ModInit(const PL_API* a, const char* modDir) {
    api = a;
    if (api->version < 3) return 1;
    pl::Init(api);
    std::string ini = std::string(modDir) + "\\camera.ini";
    cfg.fpKey = pl::IniKey(ini, "Keys", "FirstPerson", cfg.fpKey);
    cfg.freeCursorKey = pl::IniKey(ini, "Keys", "FreeCursor", cfg.freeCursorKey);
    cfg.sensitivity = pl::IniFloat(ini, "FirstPerson", "MouseSensitivity", cfg.sensitivity);
    cfg.eyeHeight = pl::IniFloat(ini, "FirstPerson", "EyeHeight", cfg.eyeHeight);
    cfg.forward = pl::IniFloat(ini, "FirstPerson", "ForwardOffset", cfg.forward);
    cfg.fov = pl::IniFloat(ini, "FirstPerson", "FieldOfView", cfg.fov);
    cfg.invertY = pl::IniKey(ini, "FirstPerson", "InvertY", cfg.invertY);
    cfg.disableTurnKeys = pl::IniKey(ini, "FirstPerson", "DisableTurnKeys", cfg.disableTurnKeys);
    cfg.lookKey = pl::IniKey(ini, "Keys", "MouseLook", cfg.lookKey);
    cfg.lookWhileMoving = pl::IniKey(ini, "FirstPerson", "LookWhileMoving", cfg.lookWhileMoving);
    cfg.forwardKey = pl::IniKey(ini, "Keys", "Forward", cfg.forwardKey);
    cfg.backKey = pl::IniKey(ini, "Keys", "Back", cfg.backKey);
    api->AddConsoleCommand(kName, "fp", "toggle first-person camera", CmdFp, nullptr);
    api->AddConsoleCommand(kName, "fpinfo", "log camera positions (for tuning EyeHeight)", CmdInfo, nullptr);
    api->HookFunction("/Script/UMG.WidgetBlueprintLibrary:SetInputMode_UIOnly", OnUiOnly, nullptr, nullptr);
    api->HookFunction("/Script/UMG.WidgetBlueprintLibrary:SetInputMode_GameAndUI", OnGameAndUi, nullptr, nullptr);
    api->HookFunction("/Script/UMG.WidgetBlueprintLibrary:SetInputMode_GameOnly", OnGameOnly, nullptr, nullptr);
    for (const char* f : kTurnFns)  // user != null marks the input axis event (parameter "AxisValue")
        api->HookFunction((std::string(kCharBP) + f).c_str(), OnTurn, nullptr,
                          f == kTurnFns[0] ? const_cast<char*>("axis") : nullptr);
    api->OnTick(OnTick, nullptr);
    pl::Logf(kName, "ready: V first person, right mouse button / W / S to look around (keys in camera.ini)");
    return 0;
}
