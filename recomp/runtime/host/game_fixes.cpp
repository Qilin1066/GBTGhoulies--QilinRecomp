// Native replacements for game functions with latent bugs that frame rates
// above the console's bring out. Each is the original, instruction for
// instruction, but for the fix it documents; the address is in the retail
// US XBE, and qilin lift's kNative list keeps the original from being lifted.
// The shadows' fixes at the end run beside the lifted originals instead
// (rt::before_entry, rt::after_return), which qilin lift hooks from
// game.hpp's kShadowHooks.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "host.hpp"
#include "settings.hpp"
#include "strf.hpp"

namespace qilin::host {
namespace {

constexpr uint32_t kTimeStep = 0x5096C0;  // the frame's time step in seconds (the frame clock's)

float ldf(const rt::Mem& m, uint32_t a) { return std::bit_cast<float>(rt::ld32(m, a, 0)); }
void stf(const rt::Mem& m, uint32_t a, float v) { rt::st32(m, a, std::bit_cast<uint32_t>(v), 0); }

// A screen transition's countdown, as the originals run it: while the timer
// (+8) is above zero the time step comes off it, and the transition moves on
// only once it's below zero. A timer that lands on exactly zero is neither,
// and stays there for good. The console's time step is always a whole
// number of vblanks, two at least, and the timers it meets never do; a
// step that equals what's left does (the transition opened at 0x12BD2C
// starts at 1/60, so a first step of 1/60 left the game on its loading
// screen). Landing on zero counts as just past it here, which is what a step
// a hair larger would give; nothing else changes. With quick_transitions it
// runs down three times as fast (the book's screen: loading.cpp).
float count_down(const rt::Mem& m, uint32_t obj) {
    float t = ldf(m, obj + 8);
    if (t > 0.0f) {
        const auto* settings = host::d3d_config().settings;
        t -= ldf(m, host::layout_address(kTimeStep)) * (settings && settings->quick_transitions ? 3.0f : 1.0f);
        if (t == 0.0f) t = -1e-20f;
        stf(m, obj + 8, t);
    }
    return t;
}

// The transition's finish (0x12C830: ecx the object, edx 0), with esi the
// object as the original's caller has it.
void finish(rt::Context& c, uint32_t obj) {
    const uint32_t esi = c.esi;
    c.ecx = obj, c.edx = 0, c.esi = obj;
    call_guest(c, host::layout_address(0x12C830), {});
    c.esi = esi;
}

// int __cdecl update(object*) at 0x12BC80 (the first screen type's): state
// 1 (fading in) becomes 2 once the timer is below zero, clearing the flag at
// 0x510F80; state 3 (fading out) then finishes. Returns the state.
void screen_update_a(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t obj = arg(c, 0);
    const float t = count_down(m, obj);
    const uint32_t state = rt::ld32(m, obj + 4, 0);
    if (state == 1 && 0.0f > t) {
        rt::st32(m, host::layout_address(0x510F80), 0, 0);
        rt::st32(m, obj + 4, 2, 0);
    } else if (state == 3 && 0.0f > t) {
        finish(c, obj);
    }
    ret(c, rt::ld32(m, obj + 4, 0), 0);
}

// int __cdecl update(object*) at 0x12BDD0 (the third and fourth types'):
// state 1 becomes 2 once the timer is at zero or below, clearing 0x510F80;
// state 3 finishes once it's below zero, and before that plays a sound
// (0x39510(0x431370, 1, 0)) as the timer passes 0.8 of its start (+0xC).
void screen_update_b(rt::Context& c) {
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t obj = arg(c, 0);
    const float before = ldf(m, obj + 8);
    const float t = count_down(m, obj);
    const uint32_t state = rt::ld32(m, obj + 4, 0);
    if (state == 1) {
        if (!(0.0f < t)) {
            rt::st32(m, host::layout_address(0x510F80), 0, 0);
            rt::st32(m, obj + 4, 2, 0);
        }
    } else if (state == 3) {
        if (0.0f > t) {
            finish(c, obj);
        } else {
            const float mark = ldf(m, obj + 12) * ldf(m, host::layout_address(0x32B244));
            if (before > mark && mark >= t) call_guest(c, host::layout_address(0x39510), {host::layout_address(0x431370), 1, 0});
        }
    }
    ret(c, rt::ld32(m, obj + 4, 0), 0);
}

// ---- The characters' projected shadows

constexpr uint32_t kShadowCaster = 0x1211E0;     // eax an actor: its shadow's light, and the actor into the frame's casters
constexpr uint32_t kShadowDistance = 0x121160;   // esi an actor: xmm0, its distance from the camera, squared
constexpr uint32_t kShadowInView = 0xFE4D0;      // ecx a caster's middle: whether the box around it is in view
constexpr uint32_t kEffectLight = 0x1238F0;      // esi a place: eax the nearest effect's light, its distance squared to [esp + 4]
constexpr uint32_t kLevelLight = 0x52270;        // edx a place, [esp + 4] the level's lights: eax the nearest that reaches it
constexpr uint32_t kShadowPick = 0xFE480;        // which of the frame's casters get their shadow drawn
constexpr uint32_t kShadowSilhouette = 0xFE5A0;  // [esp + 4] a caster: its silhouette, before the shadow is laid on the floor
constexpr uint32_t kClothSilhouette = 0x5DA50;   // eax a cloth: the same for its shadow
constexpr uint32_t kShadowFloor = 0x64820;       // the floor's cells and movable things under a shadow or a pool of light

// The frame's casters: up to 25, of 0x25C bytes each from 0x509C20.
constexpr uint32_t kCasters = 0x509C20, kCasterSize = 0x25C, kMostCasters = 25;
constexpr uint32_t kCasterCount = 0x50D71C, kCasterLimit = 0x50D720, kCasterOrder = 0x50D724;
constexpr uint32_t kCasterBytes = 0x1E8;  // what 0xFE320 and 0xFE260 fill in of each (the rest is the place's own)
constexpr uint32_t kCasterFirst = 0x1D0, kCasterFar = 0x1D4;  // of a caster: kept before the others; its distance squared
constexpr uint32_t kShadowAlpha = 0x50D763;                   // how dark the shadows are (80), of the colour at 0x50D760

constexpr uint32_t kLightAt = 0x318, kLightAim = 0x324, kLightEased = 0x509B74, kLightSet = 0x330;
constexpr uint32_t kRandom = 0x54DD7C;  // the game's random numbers' state
constexpr uint32_t kEffectLights = 0x511B70, kEffectLightSize = 0x2C, kMostEffectLights = 32, kEffectLightCount = 0x5120F0;
constexpr uint32_t kLevelLightSize = 0x28;
constexpr uint32_t kActiveCamera = 0x5077A8, kRoom = 0x511B20;
constexpr float kEffectReach = 10000.0f;  // 100 units squared: how far an effect's light is taken from
constexpr float kShadowCutoff = 350.0f;   // the farthest from the camera a shadow is drawn
constexpr float kConsoleStep = 1.0f / 30.0f;

using Place = std::array<float, 3>;
Place ld_place(const rt::Mem& m, uint32_t a) { return {ldf(m, a), ldf(m, a + 4), ldf(m, a + 8)}; }
float apart2(const Place& a, const Place& b) {
    float sum = 0;
    for (size_t k = 0; k < 3; ++k) sum += (a[k] - b[k]) * (a[k] - b[k]);
    return sum;
}

const platform::Settings& shadow_settings() {
    static const platform::Settings defaults;
    const auto* settings = host::d3d_config().settings;
    return settings ? *settings : defaults;
}
// Whether what the console's shadows did wrong is mended: at its own frame
// rate they are left as it drew them, but for what the shadow_* settings say.
bool steady_shadows() {
    return !clock::is_virtual_console() && shadow_settings().frame_rate != platform::Settings::FrameRate::Original;
}

// What is remembered of each actor's shadow from one frame to the next.
struct ShadowActor {
    std::array<uint32_t, 3> light{};  // where its light was left at the scene's last draw
    bool lit = false;                 // `light` is one
    Place place{};                    // where the actor stood then
    int32_t effect = -1;              // the effect's light it had, and the level's
    uint32_t lamp = 0;
    uint32_t random = 0;              // the random numbers its light was last thrown off by
    float thrown = -1;                // seconds since; below zero, never
    uint32_t list = 0;                // the last list of casters it was in
    bool picked = false;              // whether it was one of the nearest there
    float opacity = 1;                // its shadow's, while the pick goes from one to another
};
// The actor 0x1211E0 is at.
struct ShadowNow {
    uint32_t actor = 0;  // none: outside it, or an actor without a shadow
    uint32_t casters = 0;
    float distance2 = 0;
    bool random_held = false;
    uint32_t random = 0;                                  // the game's own, meanwhile
    uint32_t place = 0, lights = 0, out = 0, middle = 0;  // the functions' arguments
    uint32_t lamp = 0, lamp_reach = 0;                    // a level's light altered for the call, and what it had
    uint8_t lamp_wavers = 0;
};
struct ShadowSlot {
    uint32_t actor = 0;
    float opacity = 1;  // by its distance, then the pick's too
};
struct Shadows {
    std::unordered_map<uint32_t, ShadowActor> actors;
    ShadowNow now;
    std::array<ShadowSlot, kMostCasters> slots;  // beside the game's list
    uint32_t list = 1;
    bool fresh = false;   // the list is a new one, not picked from yet
    uint32_t limit = 0;   // the game's own, during the pick
    bool dimmed = false;  // kShadowAlpha is one caster's, `alpha` the game's
    uint8_t alpha = 0;
    std::vector<Place> rests;  // the movable things' places, as the level has them, during kShadowFloor
};
thread_local Shadows t_shadows;

// A shadow's light (each actor's, relative to it): where it should be is at
// +0x324, written at every draw of the scene by 0x1211E0, and where it is at
// +0x318, which the actors' updates (0x2C2B0, 0x420D0, 0x14A2E0) move a tenth
// of the way there each frame while 0x509B74 is set. Beside a candle or a
// fire the place aimed for is thrown up to 3 units off along each axis at
// random, anew at every draw: the console's 30 draws a second and that tenth
// make a slow waver of it, and a light passing to the next one a swing of a
// third of a second. At 60 frames a second or more the shadows trembled and
// swung as many times faster, changing with the frame rate. For a step
// other than the console's the light moves by the share of the way the
// tenth is over that much time.
void ease_shadow_light(const rt::Mem& m, uint32_t actor, const ShadowActor& s, float step) {
    if (!s.lit || !rt::ld32(m, kLightEased, 0)) return;
    // A longer step than the console's moved it too little (a slow computer).
    if (!(step >= 0 && (step < 0.033f || (step > 0.034f && steady_shadows())))) return;
    std::array<uint32_t, 3> at{}, aim{};
    for (uint32_t k = 0; k < 3; ++k) at[k] = rt::ld32(m, actor + kLightAt + 4 * k, 0), aim[k] = rt::ld32(m, actor + kLightAim + 4 * k, 0);
    // Only an update's own tenth, to the bit, since that draw: not a
    // light put somewhere else, one that didn't move, or another actor's.
    const uint32_t tenth = std::bit_cast<uint32_t>(0.1f);
    if (at == s.light) return;
    for (uint32_t k = 0; k < 3; ++k)
        if (at[k] != rt::addss(rt::mulss(rt::subss(aim[k], s.light[k]), tenth), s.light[k])) return;
    const float share = 1.0f - std::pow(0.9f, std::min(step, 0.25f) * 30.0f);
    for (uint32_t k = 0; k < 3; ++k) {
        const float from = std::bit_cast<float>(s.light[k]), to = std::bit_cast<float>(aim[k]);
        stf(m, actor + kLightAt + 4 * k, from + (to - from) * share);
    }
}

void shadow_caster_begin(const rt::Mem& m, uint32_t actor) {
    Shadows& t = t_shadows;
    t.now = {};
    t.fresh = true;
    if (!rt::ld32(m, actor + 0x30C, 0)) return;    // casts no shadow: the original leaves here too
    if (t.actors.size() > 1024) t.actors.clear();  // actors long gone
    ShadowActor& s = t.actors[actor];
    // An actor's first draw, which puts its light where it should be: what is
    // known is of one gone, whose memory this one has.
    if (!rt::ld8(m, actor + kLightSet, 0)) s = {};
    const float step = ldf(m, kTimeStep);
    ease_shadow_light(m, actor, s, step);
    // One moved across the room at once (a door, a cutscene's cut) has its
    // light where it should be there at once too, by the flag of a first
    // draw, not swinging over from where it was. (+0x88: carried by another,
    // and its own place not kept.)
    const Place place = ld_place(m, actor + 8);
    if (steady_shadows() && s.lit && !rt::ld32(m, actor + 0x88, 0) && apart2(place, s.place) > 60.0f * 60.0f) {
        rt::st8(m, actor + kLightSet, 0, 0);
        s.effect = -1, s.lamp = 0, s.thrown = -1;
    }
    s.place = place;
    // A light is thrown off 30 times a second, as the console did, however
    // often the scene is drawn: by the same random numbers until the next.
    // Anew at every draw, more of them came to each stretch of the way and
    // evened out: the higher the frame rate, the smaller the waver.
    t.now.random = rt::ld32(m, kRandom, 0);
    constexpr float due = kConsoleStep - 0.0005f;
    if (step >= 0 && s.thrown >= 0 && s.thrown + step < due) {
        s.thrown += step;
        t.now.random_held = true;
        rt::st32(m, kRandom, s.random, 0);
    } else {
        s.thrown = s.thrown >= 0 ? std::max(s.thrown + step - kConsoleStep, 0.0f) : 0.0f;
        if (!(s.thrown < due)) s.thrown = 0;
        s.random = t.now.random;
    }
    t.now.casters = rt::ld32(m, kCasterCount, 0);
    t.now.actor = actor;
}

void shadow_caster_end(const rt::Mem& m) {
    Shadows& t = t_shadows;
    const ShadowNow now = std::exchange(t.now, {});
    if (!now.actor) return;
    if (now.random_held) rt::st32(m, kRandom, now.random, 0);
    if (now.lamp) {
        rt::st8(m, now.lamp + 0xC, now.lamp_wavers, 0);
        rt::st32(m, now.lamp + 0x24, now.lamp_reach, 0);
    }
    ShadowActor& s = t.actors[now.actor];
    for (uint32_t k = 0; k < 3; ++k) s.light[k] = rt::ld32(m, now.actor + kLightAt + 4 * k, 0);
    s.lit = true;
    if (now.casters >= kMostCasters || rt::ld32(m, kCasterCount, 0) != now.casters + 1) return;
    // Added to the casters. In the last fifth of the way to where shadows
    // end, its own fades out.
    ShadowSlot& slot = t.slots[now.casters];
    slot = {now.actor, 1.0f};
    if (shadow_settings().shadow_fade) slot.opacity = std::clamp((1.0f - std::sqrt(now.distance2) / kShadowCutoff) * 5.0f, 0.0f, 1.0f);
}

// The caller compares with 350 units squared: here, shadow_distance times that.
void shadow_distance_end(rt::Context& c) {
    ShadowNow& now = t_shadows.now;
    if (!now.actor) return;
    now.distance2 = std::bit_cast<float>(c.xmm[0].u[0]);
    const uint32_t times = std::clamp(shadow_settings().shadow_distance, 1u, 4u);
    if (times > 1) {
        now.distance2 /= float(times * times);
        c.xmm[0].u[0] = std::bit_cast<uint32_t>(now.distance2);
    }
}

// Of two lights about as near as each other, now one and now the other was
// taken as a character between them swayed, and its shadow swung to and fro:
// the light it has stays until another is a tenth nearer, or it is a little
// past its reach. (Distances squared.)
bool light_stays(float had, float nearest) { return nearest > had * 0.81f; }

void effect_light_end(rt::Context& c, const rt::Mem& m) {
    Shadows& t = t_shadows;
    if (!t.now.actor) return;
    ShadowActor& s = t.actors[t.now.actor];
    const float nearest = int32_t(c.eax) >= 0 ? ldf(m, t.now.out) : kEffectReach;
    int32_t used = nearest < kEffectReach ? int32_t(c.eax) : -1;
    if (steady_shadows() && s.effect >= 0 && s.effect != used && rt::ld32(m, kEffectLightCount, 0)) {
        const uint32_t had = kEffectLights + kEffectLightSize * uint32_t(s.effect);
        const float far2 = apart2(ld_place(m, t.now.place), ld_place(m, had));
        if (rt::ld32(m, had + 0x28, 0) && far2 < kEffectReach * 1.1f && (used < 0 || light_stays(far2, nearest))) {
            used = s.effect;
            c.eax = uint32_t(used);
            stf(m, t.now.out, std::min(far2, kEffectReach - 1.0f));
        }
    }
    s.effect = used < int32_t(kMostEffectLights) ? used : -1;
}

void level_light_end(rt::Context& c, const rt::Mem& m) {
    Shadows& t = t_shadows;
    if (!t.now.actor) return;
    ShadowActor& s = t.actors[t.now.actor];
    uint32_t lamp = c.eax;
    float reach = lamp ? ldf(m, lamp + 0x24) : 0.0f;
    if (steady_shadows() && s.lamp && s.lamp != lamp) {
        // Still one of this room's?
        const uint32_t first = t.now.lights + 4, count = rt::ld32(m, t.now.lights, 0);
        const uint32_t into = s.lamp - first;
        if (s.lamp >= first && into % kLevelLightSize == 0 && into / kLevelLightSize < count) {
            const Place at = ld_place(m, t.now.place);
            const float far2 = apart2(at, ld_place(m, s.lamp)), its = ldf(m, s.lamp + 0x24) * 1.05f;
            if (far2 < its * its && (!lamp || light_stays(far2, apart2(at, ld_place(m, lamp))))) lamp = s.lamp, reach = its;
        }
    }
    s.lamp = lamp;
    if (!lamp) return;
    // The caller tests the light's reach again (+0x24), and throws it off if
    // it is a flame (the byte at +0xC): what it is to see, put back after.
    t.now.lamp = lamp;
    t.now.lamp_reach = rt::ld32(m, lamp + 0x24, 0);
    t.now.lamp_wavers = rt::ld8(m, lamp + 0xC, 0);
    stf(m, lamp + 0x24, reach);
    if (!shadow_settings().shadow_waver) rt::st8(m, lamp + 0xC, 0, 0);
    c.eax = lamp;
}

// The floor's cells (0x64820's ecx) of the room the shadows fall in; 0: none.
uint32_t floor_cells(const rt::Mem& m) {
    uint32_t a = rt::ld32(m, kRoom, 0);
    if (!a || !(a = rt::ld32(m, a - 0x730, 0)) || !(a = rt::ld32(m, a, 0)) || !(a = rt::ld32(m, a + 0x10, 0))) return 0;
    return rt::ld32(m, a, 0);
}

// A shadow went at once when the box around its caster (a cell of the floor
// to each side) left the view, with the end of the shadow still in it. The
// box is taken on to where the shadow can end, 100 units from the light
// (0x64820's own far plane), and tested as the original's was.
void shadow_in_view_end(rt::Context& c, const rt::Mem& m) {
    const ShadowNow& now = t_shadows.now;
    if (c.eax || !now.actor || !steady_shadows()) return;
    const uint32_t cells = floor_cells(m);
    if (!cells) return;
    const Place middle = ld_place(m, now.middle);
    const Place light = ld_place(m, now.actor + (rt::ld32(m, kLightEased, 0) ? kLightAt : kLightAim));
    const float length = std::sqrt(apart2(light, {})), cell = ldf(m, cells + 0x38);
    const float reach = 100.0f - std::max(length, 40.0f);  // (a nearer light is put 40 units off)
    if (!(length > 0 && reach > 0 && cell > 0)) return;
    Place lo{}, hi{};
    for (size_t k = 0; k < 3; ++k) {
        const float end = middle[k] - light[k] / length * reach;
        lo[k] = std::min(middle[k], end) - cell;
        hi[k] = std::max(middle[k], end) + cell;
    }
    const uint32_t planes = rt::ld32(m, kActiveCamera, 0) + 0x138 + 0x48;
    for (uint32_t p = 0; p < 6; ++p) {
        const Place n = ld_place(m, planes + 16 * p);
        float nearest = -ldf(m, planes + 16 * p + 12);
        for (size_t k = 0; k < 3; ++k) nearest += n[k] * (n[k] < 0 ? hi[k] : lo[k]);
        if (nearest > 0) return;
    }
    c.eax = 1;
}

thread_local uint32_t t_casters_added = 0, t_caster_picks = 0;  // before the last cut, and the picks so far (shadow_report)

// Those of the casters past a limit (5, unless a level says otherwise) went
// without a shadow, the farthest from the camera first, so with more than 5
// characters in view (an ultrawide picture has nearly twice 4:3's width of
// them) shadows came and went as the camera or anyone moved. A limit of 5 or
// more is there for the console's speed: shadow_limit takes its place. A
// lower one is the level's own and stays, and so is one higher than the
// setting. Under either, a caster keeps its
// shadow until another is a tenth nearer (the 5th and the 6th, about as far
// as each other, took turns at every step), and its shadow fades out as the
// other's fades in.
//
// The drawing (0xFE960) reads the byte at +0x1D8 (the shadow falls on movable
// things too: the player's) from the caster at the same place in the list,
// not in the order at 0x50D724: once they were sorted, the player's shadow
// left the furniture for a frame or more whenever the order changed. And the
// count was cut to the limit with the list as it was, so drawing it again
// without a new one (every frame of the pause menu, and each further camera's
// view) took the list's first casters instead of the nearest. The casters
// themselves are put in the order they're drawn in, which mends both; the
// original then finds nothing to sort.
void pick_casters_begin(const rt::Mem& m) {
    Shadows& t = t_shadows;
    t.limit = rt::ld32(m, kCasterLimit, 0);
    rt::st32(m, kCasterLimit, kMostCasters, 0);
    ++t_caster_picks;
    if (!std::exchange(t.fresh, false)) return;  // the last list again, picked from already
    ++t.list;
    t_casters_added = rt::ld32(m, kCasterCount, 0);
    const uint32_t count = std::min(rt::ld32(m, kCasterCount, 0), kMostCasters);
    if (!count) return;
    const uint32_t limit = t.limit < 5 ? t.limit : std::clamp(std::max(t.limit, shadow_settings().shadow_limit), 5u, kMostCasters);
    const bool steady = steady_shadows(), fade = shadow_settings().shadow_fade;
    const auto known = [&](uint32_t i) -> ShadowActor& { return t.actors[t.slots[i].actor]; };
    std::array<uint32_t, kMostCasters> order{};
    for (uint32_t i = 0; i < count; ++i) order[i] = i;
    if (count > limit) {
        std::array<float, kMostCasters> far2{};
        std::array<bool, kMostCasters> first{};
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t caster = kCasters + kCasterSize * i;
            const ShadowActor& s = known(i);
            first[i] = rt::ld32(m, caster + kCasterFirst, 0) != 0;
            far2[i] = ldf(m, caster + kCasterFar);
            if (steady && s.picked && s.list + 1 == t.list) far2[i] *= 0.81f;
        }
        std::stable_sort(order.begin(), order.begin() + count,
                         [&](uint32_t a, uint32_t b) { return first[a] != first[b] ? first[a] : far2[a] < far2[b]; });
    }
    const float turn = std::max(ldf(m, kTimeStep), 0.0f) * 4.0f;  // a quarter of a second
    const auto slots = t.slots;
    std::array<float, kMostCasters> opacity{};
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t from = order[i];
        ShadowActor& s = known(from);
        const bool picked = i < limit;
        // One just come into view has its shadow, or none, at once.
        if (!fade || s.list + 1 != t.list) s.opacity = picked ? 1.0f : 0.0f;
        else s.opacity = std::clamp(s.opacity + (picked ? turn : -turn), 0.0f, 1.0f);
        s.list = t.list, s.picked = picked;
        if (!picked && !(s.opacity > 0)) continue;
        opacity[kept] = s.opacity;
        order[kept++] = from;
    }
    constexpr uint32_t bytes = kCasterSize * kMostCasters;
    rt::check(m, kCasters, bytes, 0);
    std::vector<uint8_t> list;
    for (uint32_t i = 0; i < kept; ++i) {
        t.slots[i] = {slots[order[i]].actor, slots[order[i]].opacity * opacity[i]};
        if (order[i] == i) continue;
        if (list.empty()) list.assign(m.base + kCasters, m.base + kCasters + bytes);
        const uint32_t to = kCasters + kCasterSize * i;
        rt::traced(to, kCasterBytes);
        std::memcpy(m.base + to, list.data() + size_t(kCasterSize) * order[i], kCasterBytes);
    }
    rt::st32(m, kCasterCount, kept, 0);
}

// Each caster's shadow at its own opacity: 0xFE960 reads the alpha after the
// silhouette (0xFE5A0) and hands it to 0x64820, where the game's is put back.
void shadow_alpha_begin(const rt::Mem& m, uint32_t caster) {
    Shadows& t = t_shadows;
    const float opacity = caster < kMostCasters ? t.slots[caster].opacity : 1.0f;
    if (opacity >= 1.0f || t.dimmed) return;
    t.alpha = rt::ld8(m, kShadowAlpha, 0);
    t.dimmed = true;
    rt::st8(m, kShadowAlpha, uint8_t(std::lround(float(t.alpha) * opacity)), 0);
}

// A room's movable things (furniture) get a shadow where their middle
// (+0x1B0) is among the cells it falls on. That is worked out once, as the
// room loads (0x44560), and what moves a thing changes its matrix only
// (+0xB0): one pushed or knocked over was tested where it had stood, and went
// without the shadow of someone beside it, or had that of someone far off.
// During the test the middle is where the thing is drawn: by the inverse of
// the matrix it was loaded with (+0x130) and the one it has.
constexpr uint32_t kThingRoom = 0x50E374, kThingCount = 0x50E384, kThingSize = 0x1E0;

uint32_t movable_things(const rt::Mem& m) {
    const uint32_t room = rt::ld32(m, kThingRoom, 0);
    return room ? rt::ld32(m, room + 0x950, 0) : 0;
}

Place moved(const rt::Mem& m, const Place& p, uint32_t matrix) {
    Place to{};
    for (uint32_t k = 0; k < 3; ++k)
        to[k] = p[0] * ldf(m, matrix + 4 * k) + p[1] * ldf(m, matrix + 16 + 4 * k) + p[2] * ldf(m, matrix + 32 + 4 * k) + ldf(m, matrix + 48 + 4 * k);
    return to;
}

void move_things_begin(const rt::Mem& m) {
    std::vector<Place>& rests = t_shadows.rests;
    rests.clear();
    const uint32_t things = movable_things(m), count = things ? std::min(rt::ld32(m, kThingCount, 0), 255u) : 0;  // (a byte in the level's data)
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t thing = things + kThingSize * i;
        const Place rest = rests.emplace_back(ld_place(m, thing + 0x1B0));
        const Place now = moved(m, moved(m, rest, thing + 0x130), thing + 0xB0);
        for (uint32_t k = 0; k < 3; ++k) stf(m, thing + 0x1B0 + 4 * k, now[k]);
    }
}

void move_things_end(const rt::Mem& m) {
    std::vector<Place>& rests = t_shadows.rests;
    if (rests.empty()) return;
    const uint32_t things = movable_things(m);
    for (uint32_t i = 0; i < rests.size(); ++i)
        for (uint32_t k = 0; k < 3; ++k) stf(m, things + kThingSize * i + 0x1B0 + 4 * k, rests[i][k]);
    rests.clear();
}

constexpr uint32_t kSetViewport = 0x1747B0;  // [esp + 4] a D3DVIEWPORT8

void shadow_floor_begin(rt::Context& c, const rt::Mem& m) {
    Shadows& t = t_shadows;
    if (std::exchange(t.dimmed, false)) rt::st8(m, kShadowAlpha, t.alpha, 0);
    // Cells are taken one to each side (eax) of a caster's. Where they are
    // too small for that to hold a shadow 100 units from its light, two.
    if (c.eax == 1 && c.ecx && steady_shadows() && ldf(m, c.ecx + 0x38) < 60.0f) c.eax = 2;
    if (rt::ld8(m, c.esp + 0x14, 0) && steady_shadows()) move_things_begin(m);
}

// Both silhouettes end by setting the frame's render target back, which sets
// the viewport to all of it (0x174170), and the camera's own comes back only
// after the last shadow (0xF6170). With a camera that shows less than the
// frame (a 4:3 one on a wider picture) every shadow was laid down stretched
// over the whole of it, away from its character's feet. The camera's is set
// again before the shadow is laid down, as 0xF6170 sets it.
void camera_viewport(rt::Context& c, const rt::Mem& m) {
    const uint32_t camera = rt::ld32(m, kActiveCamera, 0);
    if (!camera || !steady_shadows()) return;
    const uint32_t esp = c.esp, ret_to = c.ret_to;
    const uint32_t viewport = c.esp -= 0x40;  // on the stack, under what is there
    for (uint32_t k = 0; k < 4; ++k) rt::st32(m, viewport + 4 * k, rt::ld32(m, camera + 0x58 + 4 * k, 0), 0);
    stf(m, viewport + 16, 0.0f), stf(m, viewport + 20, 1.0f);
    call_guest(c, kSetViewport, {viewport});
    c.esp = esp, c.ret_to = ret_to;
}

// The mark a dead imp leaves (0x116530) stays until there are more than 16,
// when all of them (0x1162F0) start to fade, losing a hundredth at every
// update: 3.3 seconds at the console's 30 a second, 0.7 at 144. For a step
// shorter than the console's the fade gets back, before the original takes
// its hundredth, what that much time shouldn't have cost it.
constexpr uint32_t kFadeMarks = 0x1162F0, kMarkCount = 0x5462F0, kFirstMark = 0x5462F8, kMarkLoss = 0x32B124;

constexpr uint32_t kGameSpeed = 0x4312C4;  // what the game multiplies the step by

// The frame's time step in the console's (a thirtieth of a second): 1 for
// one that long or longer, which the game's own numbers are right for.
float console_steps(const rt::Mem& m) {
    const float step = ldf(m, kTimeStep), speed = ldf(m, kGameSpeed);
    // (Slower than its own by game_speed only: comfort.cpp.)
    if (speed > 0 && speed < 1) return step >= 0 ? std::min(step * 30.0f * speed, 1.0f) : 1.0f;
    return step >= 0 && step < 0.033f ? step * 30.0f : 1.0f;
}

void fade_marks_by_time(const rt::Mem& m) {
    const float steps = console_steps(m);
    if (steps == 1.0f) return;
    const bool all = int32_t(rt::ld32(m, kMarkCount, 0)) > 16;  // the original's test: each of them fades from this update on
    const float back = ldf(m, kMarkLoss) * (1.0f - steps);
    for (uint32_t mark = rt::ld32(m, kFirstMark, 0); mark; mark = rt::ld32(m, mark + 4, 0))
        if (all || !rt::ld32(m, mark + 0x30, 0)) stf(m, mark + 0x2C, ldf(m, mark + 0x2C) + back);
}

// The cloths (curtains, webs, flags), which drop a shadow of their own, move
// one step an update (0x115BB0), of the time step but at most a sixtieth of
// a second: half of the console's 30th, so there they move at half speed. At
// 60 updates a second or more the steps add up to the whole time, and they
// and their shadows swayed twice as fast; and what a step keeps of the speed
// (1 less the damping at +0x1C) was taken as many times more often, and a
// step's speed (how far the last one went) carried into a step of another
// length as it was, so an uneven frame rate shook them. For a step shorter
// than the console's:
// - the step is the console's own, for that share of its time;
// - its damping is the share of the console's over that time, and the speed
//   is scaled from the last step's length to this one's;
// - a cloth is at rest (0x1151F0: it stops until something touches it) when
//   it moves as little as the console asks over a console step, not over a
//   shorter one, which would stop it while it still sways.
// A cloth's settling when its level loads, and the other things 0x102500
// moves, don't come through 0x115BB0 and stay as they are.
constexpr uint32_t kStepCloths = 0x115BB0, kMoveCloth = 0x102500, kClothRests = 0x1151F0;
constexpr uint32_t kRestScale = 0x32B10C, kRestBelow = 0x32B200;

thread_local float t_cloth_steps = 0;  // the cloths' step in the console's while 0x115BB0 runs, else 0
struct ClothDamping {
    uint32_t cloth = 0, damping = 0;
};
thread_local ClothDamping t_cloth_damping;
thread_local uint32_t t_resting_cloth = 0;

void step_cloths_begin(const rt::Mem& m, uint32_t esp) {
    t_cloth_steps = console_steps(m);
    if (t_cloth_steps == 1.0f) return;
    // The step as the original's caller makes it, for the console's time
    // step (none while the game's time is stopped).
    if (ldf(m, esp + 4) != 0) stf(m, esp + 4, 7.2f / 60.0f * t_cloth_steps);
}

void move_cloth_begin(const rt::Mem& m, uint32_t cloth) {
    t_cloth_damping = {};
    if (t_cloth_steps == 0) return;
    thread_local std::unordered_map<uint32_t, float> last;  // each cloth's last step
    if (last.size() > 1024) last.clear();  // cloths long gone
    const auto [was, first] = last.try_emplace(cloth, 1.0f);
    const float before = std::exchange(was->second, t_cloth_steps);
    if (before == 1.0f && t_cloth_steps == 1.0f) return;
    const uint32_t damping = rt::ld32(m, cloth + 0x1C, 0);
    const float kept = std::pow(std::max(0.0f, 1.0f - std::bit_cast<float>(damping)), t_cloth_steps);
    // (Eight times at most: a hitch would throw the points off by what their
    // constraints moved them in a very short step. What a limit takes off
    // is lost for good, so an uneven frame rate mustn't reach it: at twice,
    // a frame three refreshes long in every ten stopped a swaying curtain.)
    const float scale = before > 0 ? std::min(t_cloth_steps / before, 8.0f) : 1.0f;
    t_cloth_damping = {cloth, damping};
    stf(m, cloth + 0x1C, 1.0f - kept * scale);
}

void move_cloth_end(const rt::Mem& m) {
    if (t_cloth_damping.cloth) rt::st32(m, t_cloth_damping.cloth + 0x1C, t_cloth_damping.damping, 0);
    t_cloth_damping = {};
}

void cloth_rests_end(rt::Context& c, const rt::Mem& m) {
    const uint32_t cloth = std::exchange(t_resting_cloth, 0);
    if (!cloth || !c.eax || t_cloth_steps == 0 || t_cloth_steps == 1.0f) return;
    // The original's measure: every tenth point's last move, squared.
    const uint32_t count = rt::ld32(m, cloth, 0), points = rt::ld32(m, cloth + 4, 0);
    float moved = 0;
    for (uint32_t i = 0; i < count; i += 10)
        for (uint32_t k = 0; k < 3; ++k) {
            const float by = ldf(m, points + 0x30 * i + 4 * k) - ldf(m, points + 0x30 * i + 0xC + 4 * k);
            moved += by * by;
        }
    if (moved * ldf(m, kRestScale) < ldf(m, kRestBelow) * t_cloth_steps * t_cloth_steps * float(count)) return;
    rt::st8(m, cloth + 0x1E6, 1, 0);
    c.eax = 0;
}

// A cloth's shadow is drawn if a box of 60 units each way from the cloth's
// middle is in view (0x114090), while the cloth itself goes by its own
// bounds (+0x48 to +0x54): the shadow of one longer than that vanished while
// its end was still on the screen. The box is then the cloth's bounds and
// those 60 units around them.
constexpr uint32_t kClothShadowSeen = 0x114090, kBoxInView = 0x159BA0, kView = 0x5077A8;

thread_local uint32_t t_shadow_cloth = 0;

void cloth_shadow_seen_end(rt::Context& c, const rt::Mem& m) {
    const uint32_t cloth = std::exchange(t_shadow_cloth, 0);
    if (c.eax || !cloth) return;
    for (uint32_t k = 0; k < 3; ++k) {
        stf(m, cloth + 0x60 + 4 * k, ldf(m, cloth + 0x48 + 4 * k) - 60.0f);
        stf(m, cloth + 0x6C + 4 * k, ldf(m, cloth + 0x54 + 4 * k) + 60.0f);
    }
    const uint32_t view = rt::ld32(m, kView, 0), ret_to = c.ret_to;
    call_guest(c, kBoxInView, {view + 0x138, cloth + 0x60, cloth + 0x6C, view + 0x1E0});
    c.ret_to = ret_to;  // the hooked function's own, which its caller checks
    c.eax = c.eax != 0;
}

}  // namespace

// The hooks are in the USA's layout only (Europe's is the same): qilin lift
// makes none for a build laid out otherwise.
bool shadow_fix_begin(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    ShadowNow& now = t_shadows.now;
    switch (fn) {
        case kShadowCaster: shadow_caster_begin(m, c.eax); return true;
        case kShadowDistance: return true;
        case kShadowInView: now.middle = c.ecx; return true;
        case kEffectLight: now.place = c.esi, now.out = rt::ld32(m, c.esp + 4, 0); return true;
        case kLevelLight: now.place = c.edx, now.lights = rt::ld32(m, c.esp + 4, 0); return true;
        case kShadowPick: pick_casters_begin(m); return true;
        case kShadowSilhouette: shadow_alpha_begin(m, rt::ld32(m, c.esp + 4, 0)); return true;
        case kShadowFloor: shadow_floor_begin(c, m); return true;
        case kFadeMarks: fade_marks_by_time(m); return true;
        case kStepCloths: step_cloths_begin(m, c.esp); return true;
        case kMoveCloth: move_cloth_begin(m, c.esi); return true;
        case kClothRests: t_resting_cloth = rt::ld32(m, c.esp + 4, 0); return true;
        case kClothShadowSeen: t_shadow_cloth = c.ecx; return true;
        case kClothSilhouette: return true;
        default: return false;
    }
}

bool shadow_fix_end(rt::Context& c, uint32_t fn) {
    const rt::Mem m{c.mem, c.mem_size};
    switch (fn) {
        case kShadowCaster: shadow_caster_end(m); return true;
        case kShadowDistance: shadow_distance_end(c); return true;
        case kShadowInView: shadow_in_view_end(c, m); return true;
        case kEffectLight: effect_light_end(c, m); return true;
        case kLevelLight: level_light_end(c, m); return true;
        case kShadowPick: rt::st32(m, kCasterLimit, t_shadows.limit, 0); return true;
        case kStepCloths: t_cloth_steps = 0; return true;
        case kMoveCloth: move_cloth_end(m); return true;
        case kClothRests: cloth_rests_end(c, m); return true;
        case kClothShadowSeen: cloth_shadow_seen_end(c, m); return true;
        case kShadowSilhouette: case kClothSilhouette: camera_viewport(c, m); return true;
        case kShadowFloor: move_things_end(m); return true;
        case kFadeMarks: return true;
        default: return false;
    }
}

// 0x64820 leaves out the cells on one side of a caster's when it stands in
// the first fifth of its cell (0x32B3A4), or the last (0x32B244): the end of a
// long shadow was cut at the cell's edge, and came and went as the caster
// crossed those lines. It is given fifths nobody stands in; the cells the
// shadow doesn't reach still fail its own test against the light's view.
float shadow_cell_edge(uint32_t address, float edge) {
    if (!steady_shadows()) return edge;
    return address == 0x32B3A4 ? -1e6f : 1e6f;
}

// Of each caster: where it is (+0x08), how large (+0x14), its light's place
// (+0x1DC, as 0xFE5A0 last used it), how far it is from the camera (+0x1D4,
// squared) and whether its shadow falls on movable things too (+0x1D8). A
// shadow that flickers with its light shows as a light that jumps from one
// frame to the next, one that comes and goes as a changing count.
std::string shadow_report(rt::Context& c) {
    if (layout_address(kTimeStep) != kTimeStep) return "not known in this build's layout\n";
    const rt::Mem m{c.mem, c.mem_size};
    const uint32_t count = rt::ld32(m, kCasterCount, 0), limit = rt::ld32(m, kCasterLimit, 0);
    std::string s = strf("%u drawn, limit %u", count, limit);
    // (Without the hooks the game was lifted before they were, or no scene has been drawn yet.)
    s += t_caster_picks ? strf(", %u added before the last pick (%u picks so far)\n", t_casters_added, t_caster_picks)
                        : std::string(", the shadows' hooks haven't run\n");
    for (uint32_t i = 0; i < std::min(count, kMostCasters); ++i) {
        const uint32_t at = kCasters + kCasterSize * i;
        auto f = [&](uint32_t offset) { return double(ldf(m, at + offset)); };
        s += strf("  caster %u order=%u at=(%.2f %.2f %.2f) size=%.2f light=(%.3f %.3f %.3f) distance=%.1f movable=%u\n", i,
                  uint32_t(rt::ld8(m, kCasterOrder + i, 0)), f(0x08), f(0x0C), f(0x10), f(0x14), f(0x1DC), f(0x1E0), f(0x1E4),
                  std::sqrt(f(0x1D4)), uint32_t(rt::ld8(m, at + 0x1D8, 0)));
    }
    return s;
}

void register_game_fixes() {
    register_hle(build_address("screen update a"), "a screen transition's update (first type)", screen_update_a);
    register_hle(build_address("screen update b"), "a screen transition's update (third and fourth types)", screen_update_b);
}

}  // namespace qilin::host
