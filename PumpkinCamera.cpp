// PumpkinCamera - first-person camera for Pumpkin Days (PumpkinLoader C++ mod).
//
// V (camera.ini) toggles first person. In first person the mouse looks around (cursor hidden);
// hold Left Alt to get the cursor back (menus, clicking things). Console: fp, fpinfo
//
// How it works: the player's camera hangs on a SpringArm 400 units behind the character.
// First person sets that arm to length 0 at eye height, makes it follow the controller's
// rotation (so it can look up / down), hides the character's head for the local view only
// (other players still see you; the body and arms stay visible and keep animating, so tool
// animations and their sounds work) and turns mouse movement into controller yaw / pitch. Everything is restored when you switch back.
#include <PumpkinLoader/PLHelpers.hpp>

#include <cmath>
#include <string>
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
    int showBody = 1;           // 1 = only the head is hidden in first person; 0 = the whole body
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
std::vector<PL_Object*> g_noShadow;  // hidden head parts whose shadow we turned off (restored later)
struct FNameRaw { int32_t index, number; };
struct TickFlag { PL_Object* mesh; uint8_t value; };
struct HiddenBone { PL_Object* mesh; FNameRaw bone; };
std::vector<HiddenBone> g_hiddenBones;  // head bones we hid
std::vector<TickFlag> g_tickFlags;      // skeletal meshes set to always animate, with their old setting
bool g_bodyHidden = false;
void ShowBody();
bool g_lookPrimed = false;
float g_eyeZ = 0.0f;  // eye height above the arm (first person)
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
// Scroll wheel: the game zooms the camera arm in and out. In first person the arm has to stay at
// length 0, so the zoom input and the function it calls get the value 0 (no zoom, no flicker).
const char* const kZoomFns[] = {
    "InpAxisEvt_Zoom In/Out_K2Node_InputAxisEvent_246",  // mouse wheel axis
    "SimulateCameraZoom",
};
int OnZoom(void* user, PL_Object*, PL_Object* fn, void* params) {
    if (!g_fp || !g_fpChar || !params) return 0;
    const int off = api->GetParamOffset(fn, user ? "AxisValue" : "Value");
    if (off >= 0) *reinterpret_cast<float*>(static_cast<char*>(params) + off) = 0.0f;
    return 0;
}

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
void SetCastShadow(PL_Object* comp, bool v) {
    pl::Call c(pl::Fn("/Script/Engine.PrimitiveComponent:SetCastShadow"));
    c.Set<bool>("NewCastShadow", v).Run(comp);
}
// A part hidden from your own view still casts its shadow: in first person that shadow (the hair,
// a beard, a hat) lies right under the camera, on the floor and on your own shirt. So it goes too.
void HidePart(PL_Object* comp) {
    SetOwnerNoSee(comp, true);
    g_hidden.push_back(comp);
    if (pl::GetBool(comp, "CastShadow", true)) {
        SetCastShadow(comp, false);
        g_noShadow.push_back(comp);
    }
}

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string NameOf(const FNameRaw& n) {
    char buf[128] = {};
    api->ReadFName(&n, buf, sizeof buf);
    return buf;
}
std::string ObjName(PL_Object* o) {
    char buf[128] = {};
    api->GetName(o, buf, sizeof buf);
    return buf;
}

// Head bone of a skeletal mesh: "head" itself, else the first bone with "head" in its name
// (bones are listed parent first, so that is the top of the head chain). GetBoneName gives
// None past the last bone.
bool FindHeadBone(PL_Object* mesh, FNameRaw& out) {
    PL_Object* fn = pl::Fn("/Script/Engine.SkinnedMeshComponent:GetBoneName");
    if (!fn) return false;
    bool found = false;
    for (int32_t i = 0; i < 512; ++i) {
        pl::Call c(fn);
        c.Set<int32_t>("BoneIndex", i).Run(mesh);
        FNameRaw n = c.Get<FNameRaw>("ReturnValue");
        const std::string name = Lower(NameOf(n));
        if (name.empty() || name == "none") break;
        if (name == "head") { out = n; return true; }
        if (!found && name.find("head") != std::string::npos && name.find("end") == std::string::npos) {
            out = n;
            found = true;
        }
    }
    return found;
}

bool IsHeadPart(PL_Object* comp) {
    // By the part's name or the socket it hangs on. The player's head parts in Pumpkin Days are
    // Eyes, Mouth, Chin (the beard), Eyebrows, Hair, Hat, Glasses, Earrings, Cheeks and Hair Skel.
    const char* const words[] = {"head", "hair", "hat", "face", "facial", "eye", "brow", "lash", "glass", "beard",
                                 "mustache", "moustache", "goatee", "stubble", "sideburn", "helmet", "mask",
                                 "mouth", "teeth", "nose", "chin", "cheek", "earring"};
    std::string socket;
    if (auto* s = pl::Field<FNameRaw>(comp, "AttachSocketName")) socket = Lower(NameOf(*s));
    const std::string name = Lower(ObjName(comp));
    for (const char* w : words)
        if (socket.find(w) != std::string::npos || name.find(w) != std::string::npos) return true;
    // Or by the folder its mesh comes from (not by words in the mesh's name: "hat" is in Hatchet,
    // "cap" in the Capris pants): face parts, hats, glasses and earrings.
    PL_Object* m = pl::ObjField(comp, "StaticMesh");
    if (!m) m = pl::ObjField(comp, "SkeletalMesh");
    if (m) {
        char buf[256] = {};
        api->GetPathName(m, buf, sizeof buf);
        const std::string path = Lower(buf);
        const char* const folders[] = {"/character/body_parts/chin/", "/character/body_parts/cheeks/",
                                       "/character/body_parts/mouth/", "/character/body_parts/eyes/",
                                       "/character/body_parts/eyebrows/", "/character/body_parts/hair/",
                                       "/character/clothes/hats/", "/jewelry/glasses/", "/jewelry/earrings/"};
        for (const char* f : folders)
            if (path.find(f) != std::string::npos) return true;
    }
    return false;
}

// First person keeps the body, arms and held tools visible (so you see yourself pick things up)
// and hides only the head: its bone on the skeletal meshes, and parts attached to the head
// (hair, hats, glasses, the beard on the Chin part, mouth, cheeks, earrings) for the local view. Skeletal meshes are also set to always animate: by
// default the engine stops animating a mesh that is not drawn, and the game plays its footstep
// and tool sounds from the animations. camera.ini ShowBody=0 hides the whole body instead.
void HideBody(PL_Object* ch) {
    ShowBody();
    PL_Object* fnHideBone = pl::Fn("/Script/Engine.SkinnedMeshComponent:HideBoneByName");
    const int32_t n = api->ObjectCount();
    for (int32_t i = 0; i < n; ++i) {
        PL_Object* o = api->ObjectAt(i);
        // Only the character's own parts (all of its head parts are: Chin holds the beard). Do not
        // follow other components' attachments here: one being deleted can point at freed memory.
        if (!o || pl::OuterOf(o) != ch) continue;
        if (!api->FindFunction(o, "SetOwnerNoSee")) continue;  // not a PrimitiveComponent
        const bool skinned = api->FindFunction(o, "HideBoneByName") != nullptr;
        if (skinned) {
            if (uint8_t* flag = pl::Field<uint8_t>(o, "MeshComponentUpdateFlag")) {
                g_tickFlags.push_back({o, *flag});
                *flag = 0;  // AlwaysTickPoseAndRefreshBones
            }
        }
        if (pl::GetBool(o, "bOwnerNoSee")) continue;  // already hidden by the game
        if (!cfg.showBody) {
            HidePart(o);
            continue;
        }
        // Bones are hidden only on a mesh that animates itself: one that copies the pose of the
        // body (MasterPoseComponent set, like clothes) keeps no bone visibility of its own, and
        // hiding a bone there crashes the game.
        bool ownBones = skinned && pl::ObjField(o, "SkeletalMesh");
        if (ownBones)
            if (auto* weak = pl::Field<int32_t>(o, "MasterPoseComponent")) ownBones = weak[1] == 0;  // {index, serial}: serial 0 = not set
        FNameRaw head{};
        if (ownBones && fnHideBone && FindHeadBone(o, head)) {
            // Hiding a bone shrinks it to a point, and the neck skin that bends with the head is
            // pulled into that point: a cone right in front of the camera. Hide from the neck
            // (the head's parent) instead, so the point sits down at the shoulders, under the shirt.
            if (PL_Object* fnParent = pl::Fn("/Script/Engine.SkinnedMeshComponent:GetParentBone")) {
                pl::Call pc(fnParent);
                pc.Set<FNameRaw>("BoneName", head).Run(o);
                FNameRaw parent = pc.Get<FNameRaw>("ReturnValue");
                if (Lower(NameOf(parent)).find("neck") != std::string::npos) head = parent;
                else pl::Logf(kName, "first person: head bone's parent is %s (not a neck), hiding the head", NameOf(parent).c_str());
            }
            pl::Call c(fnHideBone);
            c.Set<FNameRaw>("BoneName", head).Set<uint8_t>("PhysBodyOption", 0).Run(o);
            g_hiddenBones.push_back({o, head});
            pl::Logf(kName, "first person: hid bone %s of %s", NameOf(head).c_str(), ObjName(o).c_str());
        } else if (IsHeadPart(o)) {
            HidePart(o);
            pl::Logf(kName, "first person: hid %s", ObjName(o).c_str());
        } else {
            PL_Object* m = pl::ObjField(o, "SkeletalMesh");
            if (!m) m = pl::ObjField(o, "StaticMesh");
            pl::Logf(kName, "first person: kept %s (%s)", ObjName(o).c_str(), m ? ObjName(m).c_str() : "-");
        }
    }
    g_bodyHidden = true;
}

void ShowBody() {
    for (PL_Object* o : g_hidden) SetOwnerNoSee(o, false);
    for (PL_Object* o : g_noShadow) SetCastShadow(o, true);
    g_noShadow.clear();
    if (PL_Object* fn = pl::Fn("/Script/Engine.SkinnedMeshComponent:UnHideBoneByName"))
        for (const auto& b : g_hiddenBones) {
            pl::Call c(fn);
            c.Set<FNameRaw>("BoneName", b.bone).Run(b.mesh);
        }
    for (const auto& f : g_tickFlags)
        if (uint8_t* flag = pl::Field<uint8_t>(f.mesh, "MeshComponentUpdateFlag")) *flag = f.value;
    g_hidden.clear();
    g_hiddenBones.clear();
    g_tickFlags.clear();
    g_bodyHidden = false;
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
    pl::Vec3 armPos = CompLocation(arm), actorPos = ActorLocation(ch);
    if (eye <= 0.0f) {
        // Where the character's eyes really are: its Eyes part. The engine's BaseEyeHeight (64) is
        // at the neck of this big-headed character, so you looked into your own shirt collar.
        PL_Object* eyes = pl::ObjField(ch, "Eyes");
        for (int32_t i = 0, n = api->ObjectCount(); !eyes && i < n; ++i)  // not a field: find the part by name
            if (PL_Object* o = api->ObjectAt(i); o && pl::OuterOf(o) == ch && ObjName(o) == "Eyes") eyes = o;
        if (eyes) {
            static PL_Object* ks = pl::Fn("/Script/Engine.Default__KismetSystemLibrary");
            pl::Call b(pl::Fn("/Script/Engine.KismetSystemLibrary:GetComponentBounds"));
            b.Set<PL_Object*>("Component", eyes).Run(ks);
            const pl::Vec3 o = b.Get<pl::Vec3>("Origin"), e = b.Get<pl::Vec3>("BoxExtent");
            if (e.z > 0.0f && o.z > actorPos.z && o.z < actorPos.z + 200.0f) eye = o.z - actorPos.z;
        }
        if (eye <= 0.0f) {
            float* base = pl::Field<float>(ch, "BaseEyeHeight");
            eye = base ? *base : 64.0f;
        }
    }
    float z = (actorPos.z + eye) - armPos.z;
    pl::Logf(kName, "first person: arm length %.0f, arm z %.1f, actor z %.1f, eye %.1f -> offset %.1f",
             *len, armPos.z, actorPos.z, eye, z);

    pl::SetBool(arm, "bDoCollisionTest", false);
    pl::SetBool(arm, "bUsePawnControlRotation", true);
    pl::SetBool(arm, "bEnableCameraLag", false);
    pl::SetBool(arm, "bEnableCameraRotationLag", false);
    g_eyeZ = z;
    *target = pl::Vec3{0.0f, 0.0f, z};
    *socket = pl::Vec3{0.0f, 0.0f, 0.0f};  // the forward offset is kept level every tick (FollowView)
    *len = 0.0f;
    if (fov) *fov = cfg.fov;
    if (!g_bodyHidden) HideBody(ch);  // still hidden from before: keep that state
    g_fpChar = ch;
    g_fpCharIndex = pl::IndexOf(ch);
    g_lookPrimed = false;
    pl::Logf(kName, "first person on (%zu meshes, %zu head bones hidden)", g_hidden.size(), g_hiddenBones.size());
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
        g_noShadow.clear();
        g_hiddenBones.clear();
        g_tickFlags.clear();
        g_bodyHidden = false;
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

// True while a text box (the chat input, a name field, a sign) has keyboard focus: then V is a
// letter being typed, not the camera key. Checked only when the key is pressed.
bool TextBoxFocused() {
    static PL_Object* classes[4] = {};
    static bool looked = false;
    if (!looked) {
        const char* const paths[] = {"/Script/UMG.EditableText", "/Script/UMG.EditableTextBox",
                                     "/Script/UMG.MultiLineEditableText", "/Script/UMG.MultiLineEditableTextBox"};
        for (int i = 0; i < 4; ++i) classes[i] = api->FindObject(paths[i]);
        looked = true;
    }
    const int32_t n = api->ObjectCount();
    for (int32_t i = 0; i < n; ++i) {
        PL_Object* o = api->ObjectAt(i);
        if (!o) continue;
        PL_Object* cls = api->GetClass(o);
        if (!cls || (cls != classes[0] && cls != classes[1] && cls != classes[2] && cls != classes[3])) continue;
        if (ObjName(o).rfind("Default__", 0) == 0) continue;
        PL_Object* fn = api->FindFunction(o, "HasKeyboardFocus");
        if (!fn) continue;
        pl::Call c(fn);
        if (c.Run(o).Get<bool>("ReturnValue")) return true;
    }
    return false;
}

void ToggleFp() {
    g_fp = !g_fp;
    Say(g_fp ? "First person ON (hold the right mouse button or walk to look around)" : "First person OFF");
}

// The camera sits ForwardOffset in front of the eyes, in the LEVEL direction you look: an offset
// along the view itself would move the camera down into the chest when you look down (you would
// see the inside of your shirt and flickering body parts).
void FollowView(PL_Object* ch) {
    PL_Object* arm = Arm(ch);
    PL_Object* pc = pl::LocalController();
    pl::Vec3* target = arm ? pl::Field<pl::Vec3>(arm, "TargetOffset") : nullptr;
    if (!target || !pc) return;
    pl::Call get(pl::Fn("/Script/Engine.Controller:GetControlRotation"));
    const pl::Rot3 r = get.Run(pc).Get<pl::Rot3>("ReturnValue");
    const float yaw = r.yaw * 3.14159265f / 180.0f;
    // Looking down, the camera moves further forward (up to 15 more at straight down), so it stays
    // in front of your chest and shoulders while the walk animation swings them.
    const float pitch = r.pitch > 180.0f ? r.pitch - 360.0f : r.pitch;
    const float fwd = cfg.forward + (pitch < 0.0f ? -pitch / 85.0f * 15.0f : 0.0f);
    *target = pl::Vec3{std::cos(yaw) * fwd, std::sin(yaw) * fwd, g_eyeZ};
}

void OnTick(void*, float) {
    if (pl::KeyPressed(cfg.fpKey) && !TextBoxFocused()) ToggleFp();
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
        FollowView(ch);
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
    cfg.showBody = pl::IniKey(ini, "FirstPerson", "ShowBody", cfg.showBody);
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
    for (const char* f : kZoomFns)
        api->HookFunction((std::string(kCharBP) + f).c_str(), OnZoom, nullptr,
                          f == kZoomFns[0] ? const_cast<char*>("axis") : nullptr);
    api->OnTick(OnTick, nullptr);
    pl::Logf(kName, "ready: V first person, right mouse button / W / S to look around (keys in camera.ini)");
    return 0;
}
