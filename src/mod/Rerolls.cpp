/*
 * Rerolls - reroll enchantment table offers with one button press.
 *
 * How the game works (verified in libminecraftpe.so of the supported build):
 *   - The enchanting offers are produced by EnchantingContainerManagerModel's
 *     "update options" function. It reads the player's enchantment seed through
 *     Player::getEnchantmentSeed() (an int at Player + 0xAD8) and the player is the
 *     Player* stored at Model + 0x30. The function then sends PlayerEnchantOptionsPacket.
 *
 * What this mod does:
 *   - Pressing the button stores a fresh random seed as "pending".
 *   - Whenever the game next runs the "update options" function (opening the table, moving
 *     the item, ...), the pending seed is written into the model's own player first, so the
 *     offers come out different.
 *   - If the table is open right now, the next player tick re-runs the "update options"
 *     function itself, so the new offers appear immediately.
 *
 * Mod-menu / HUD-button setup is adapted from the FreeLook native mod by NexCaise
 * (CPNC-1.0, see files/LICENSE). Unofficial; personal / non-commercial use only.
 */
#include "mod/Rerolls.h"
#include "mod/EnchantScan.h"
#include "mod/icons.hpp"
#include "mc/Actor.h"
#include "pl_modmenu_compat.hpp"

#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>

namespace {
// ---- ids ------------------------------------------------------------------
const char *kModuleId = "rerolls.main";
const char *kModId = "Rerolls";
const char *kButtonId = "rerolls.button";
const char *kUseCustomButtonKey = "use_custom_button";
const char *kButtonOpacityKey = "button_opacity";

// ---- state ----------------------------------------------------------------
std::atomic_bool g_lifecycleEnabled{false};
std::atomic_bool g_moduleEnabled{false};
std::atomic_bool g_useCustomButton{true};
std::atomic_bool g_buttonRegistered{false};
std::atomic<float> g_buttonOpacity{1.0f};
std::mutex g_buttonRegistryMutex;

std::atomic<int32_t> g_pendingSeed{0};          // 0 = nothing pending
std::atomic<void *> g_model{nullptr};           // last EnchantingContainerManagerModel that ran "update options"
std::atomic_bool g_trackingOk{false};           // destructor hooks installed -> g_model can be trusted
std::atomic<uint32_t> g_requested{0};          // button presses accepted
std::atomic<uint32_t> g_applied{0};            // times a new seed was actually written for the table
std::atomic_bool g_labelThreadRun{false};
std::atomic_bool g_updateHooked{false};         // the "update options" hook is installed
std::string g_status = "starting";              // shown in the Mod Menu description

uintptr_t g_addrUpdate = 0;      // EnchantingContainerManagerModel "update options" function
uintptr_t g_addrDtor0 = 0;       // EnchantingContainerManagerModel destructors (keep g_model valid)
uintptr_t g_addrDtor1 = 0;
uintptr_t g_addrServerTick = 0;  // ServerPlayer tick
uintptr_t g_addrLocalTick = 0;   // LocalPlayer tick

// EnchantingContainerManagerModel::mPlayer (Player*) and Player::mEnchantmentSeed (int).
// Defaults match the build the signatures were taken from; the structural scan below overwrites
// them with the values found in the running game.
std::size_t g_modelPlayerOffset = 0x30;
std::size_t g_seedOffset = 0xAD8;
std::string g_foundBy = "not found";

void onButtonEvent(std::string_view, pl::modmenu::ButtonEvent event, float value);

// Cheap "is this memory mapped" test: write() copies from the buffer and fails
// with EFAULT instead of crashing if the pointer is bad.
bool readable(const void *p, size_t n) noexcept {
    static int fds[2] = {-1, -1};
    if (!p || n == 0 || n > 64) return false;
    if (fds[0] < 0 && pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) {
        fds[0] = -1;
        return false;
    }
    const ssize_t w = ::write(fds[1], p, n);
    if (w < 0) return false;
    char sink[64];
    (void) ::read(fds[0], sink, sizeof(sink));
    return true;
}

void logInfo(const std::string &msg) {
    rerolls::Rerolls::getInstance().getSelf().getLogger().info("{}", msg);
}

// ---- crash guard --------------------------------------------------------------------
// If the game ever crashes while the "update options" hook is running for the first time, the next
// launch notices and keeps that hook disabled for this game build + mod version, so a bad match can
// never put the player in a crash loop.
constexpr const char *kModVersion = "1.5.0";
std::string g_buildTag;                      // "<module code size>:<mod version>"
std::atomic<int64_t> g_armedAtMs{0};         // 0 = not armed
std::atomic_bool g_guardArmed{false};

std::filesystem::path guardPath(const char *name) {
    std::error_code ec;
    auto dir = rerolls::Rerolls::getInstance().getSelf().getDataDir();
    std::filesystem::create_directories(dir, ec);
    return dir / name;
}

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool guardBlocksHook() {
    std::error_code ec;
    const auto armed = guardPath("hook_armed.txt");
    const auto disabled = guardPath("hook_disabled.txt");
    if (std::filesystem::exists(armed, ec)) {
        // Only treat an armed marker from this exact build as a crash. A marker left by an
        // older build must not disable a newly fixed hook.
        std::ifstream armedIn(armed);
        std::string armedTag;
        if (armedIn && std::getline(armedIn, armedTag) && armedTag == g_buildTag) {
            std::ofstream(disabled) << g_buildTag;
            std::filesystem::remove(armed, ec);
            return true;
        }
        std::filesystem::remove(armed, ec);
    }
    std::ifstream in(disabled);
    std::string tag;
    if (in && std::getline(in, tag) && tag == g_buildTag) return true;
    return false;
}

void armGuard() {
    if (g_guardArmed.exchange(true)) return;
    std::ofstream(guardPath("hook_armed.txt")) << g_buildTag;
}

void disarmGuard() {
    if (!g_guardArmed.exchange(false)) return;
    g_armedAtMs.store(0, std::memory_order_relaxed);
    std::error_code ec;
    std::filesystem::remove(guardPath("hook_armed.txt"), ec);
}

// Called from time to time: once the hook has survived a few seconds, forget the "armed" marker.
void maybeDisarmGuard() {
    const int64_t at = g_armedAtMs.load(std::memory_order_relaxed);
    if (at != 0 && nowMs() - at > 8000) disarmGuard();
}

bool featureOn() noexcept {
    return g_lifecycleEnabled.load(std::memory_order_relaxed) && g_moduleEnabled.load(std::memory_order_relaxed);
}

int32_t makeSeed() {
    static std::mt19937 rng(static_cast<uint32_t>(
        std::chrono::steady_clock::now().time_since_epoch().count() ^ 0x9E3779B9u));
    std::uniform_int_distribution<int32_t> dist(1, 0x7FFFFFFF);
    return dist(rng);
}

void requestReroll() {
    if (!featureOn()) return;
    maybeDisarmGuard();
    if (!g_updateHooked.load(std::memory_order_relaxed)) {
        // Without the game's own options function we cannot be sure where the seed lives in THIS game
        // version, and writing to a guessed offset can corrupt memory. So do nothing.
        logInfo("Rerolls: offers hook missing for this game version - reroll disabled (see Mod Menu status)");
        return;
    }
    g_pendingSeed.store(makeSeed(), std::memory_order_release);
    g_requested.fetch_add(1, std::memory_order_relaxed);
}

void *modelPlayer(void *model) noexcept {
    if (!model) return nullptr;
    auto *slot = reinterpret_cast<char *>(model) + g_modelPlayerOffset;
    if (!readable(slot, sizeof(void *))) return nullptr;
    void *player = nullptr;
    std::memcpy(&player, slot, sizeof(player));
    return player;
}

// Writes `seed` into the player's enchantment seed.
bool writeSeed(void *player, int32_t seed) noexcept {
    if (!player) return false;
    auto *slot = reinterpret_cast<char *>(player) + g_seedOffset;
    if (!readable(slot, sizeof(int32_t))) return false;
    int32_t oldSeed = 0;
    std::memcpy(&oldSeed, slot, sizeof(oldSeed));
    std::memcpy(slot, &seed, sizeof(seed));
    g_applied.fetch_add(1, std::memory_order_relaxed);
    logInfo("Rerolls: enchantment seed " + std::to_string(oldSeed) + " -> " + std::to_string(seed));
    return true;
}

// ---- HUD button ----------------------------------------------------------------------
float parseOpacity(std::string_view value, float fallback) noexcept {
    std::string text(value);
    char *end = nullptr;
    const float parsed = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || !std::isfinite(parsed)) return fallback;
    return std::clamp(parsed, 0.0f, 100.0f) / 100.0f;
}

std::string applySvgOpacity(std::string_view svg, float opacity) {
    std::string result(svg);
    const std::size_t svgTagEnd = result.find('>');
    if (svgTagEnd == std::string::npos) return result;
    const std::size_t svgTagStart = result.find("<svg");
    if (svgTagStart == std::string::npos || svgTagStart > svgTagEnd) return result;
    const std::string attribute = " opacity=\"" + std::to_string(opacity) + "\"";
    result.insert(svgTagEnd, attribute);
    return result;
}

void unregisterCustomButton() {
    std::lock_guard lock(g_buttonRegistryMutex);
    if (!g_buttonRegistered.exchange(false, std::memory_order_acq_rel)) return;
    pl::modmenu::unregisterButton(kButtonId);
}

bool registerCustomButton() {
    std::lock_guard lock(g_buttonRegistryMutex);
    if (g_buttonRegistered.load(std::memory_order_acquire)) return true;
    if (!g_useCustomButton.load(std::memory_order_relaxed)) return true;

    pl::modmenu::ButtonInfo button{};
    button.buttonId = kButtonId;
    button.moduleId = kModuleId;
    button.displayName = "Reroll Enchants";
    button.modId = kModId;
    {
        const uint32_t req = g_requested.load(std::memory_order_relaxed);
        const uint32_t app = g_applied.load(std::memory_order_relaxed);
        // Shows "pressed/applied" so you can see whether presses register and whether the table used the new seed.
        button.label = req == 0 ? std::string() : (std::to_string(req) + "/" + std::to_string(app));
    }
    button.androidKeyCode = 0;
    button.behavior = pl::modmenu::ButtonBehavior::Click;
    button.defaultVisible = true;
    button.stylePreset = pl::modmenu::ButtonStylePreset::Keycap;
    button.normalBgColor = 0x01000000u;
    button.activeBgColor = 0x01000000u;
    button.borderColor = 0x01000000u;
    button.textColor = 0x01000000u;
    button.activeTextColor = 0x01000000u;
    button.widthScale = 1.0f;
    button.heightScale = 1.0f;
    button.iconFormat = pl::modmenu::ButtonIconFormat::Svg;
    button.hideLabelWhenIconPresent = false;

    const float opacity = g_buttonOpacity.load(std::memory_order_relaxed);
    const bool hookOk = g_updateHooked.load(std::memory_order_relaxed);
    const std::string normalSvg = applySvgOpacity(hookOk ? rerolls::icons::kNormalSvg : rerolls::icons::kFailSvg, opacity);
    const std::string activeSvg = applySvgOpacity(hookOk ? rerolls::icons::kActiveSvg : rerolls::icons::kFailSvg, opacity);
    button.iconData.assign(normalSvg.begin(), normalSvg.end());
    button.activeIconData.assign(activeSvg.begin(), activeSvg.end());
    button.onEvent = onButtonEvent;

    if (!pl::modmenu::registerButton(button)) return false;
    g_buttonRegistered.store(true, std::memory_order_release);
    return true;
}

void onModuleToggle(std::string_view, bool enabled) { g_moduleEnabled.store(enabled, std::memory_order_relaxed); }

void onConfigChanged(std::string_view, std::string_view key, std::string_view value) {
    if (key == kUseCustomButtonKey) {
        const bool useCustomButton = value == "true" || value == "1" || value == "on" || value == "enabled";
        g_useCustomButton.store(useCustomButton, std::memory_order_relaxed);
        if (useCustomButton) {
            if (!registerCustomButton()) g_useCustomButton.store(false, std::memory_order_relaxed);
        } else {
            unregisterCustomButton();
        }
        return;
    }

    if (key == kButtonOpacityKey) {
        const float current = g_buttonOpacity.load(std::memory_order_relaxed);
        g_buttonOpacity.store(parseOpacity(value, current), std::memory_order_relaxed);
        if (g_useCustomButton.load(std::memory_order_relaxed)) {
            unregisterCustomButton();
            if (!registerCustomButton()) g_useCustomButton.store(false, std::memory_order_relaxed);
        }
    }
}

void onKeybind(std::string_view, std::string_view, bool isDown) {
    if (!isDown) return;
    if (g_useCustomButton.load(std::memory_order_relaxed)) return; // button mode: ignore keybind
    requestReroll();
}

void onButtonEvent(std::string_view, pl::modmenu::ButtonEvent event, float) {
    if (event != pl::modmenu::ButtonEvent::Click) return;
    if (!g_useCustomButton.load(std::memory_order_relaxed)) return;
    requestReroll();
}

bool registerUi() {
    pl::modmenu::ModuleInfo module{};
    module.moduleId = kModuleId;
    module.displayName = "Reroll Enchants";
    static std::string description;
    description =
        "Press the button to roll a new enchantment seed so the enchanting table offers different "
        "enchantments (open the table, or take the item out and put it back, to see them). Status: " + g_status;
    module.description = description.c_str();
    module.modId = kModId;
    module.defaultEnabled = true;
    module.hideInHudEditor = false;

    pl::modmenu::ConfigEntry triggerMode{};
    triggerMode.key = kUseCustomButtonKey;
    triggerMode.displayName = "Use Custom Button";
    triggerMode.type = pl::modmenu::ConfigType::Toggle;
    triggerMode.defaultValue = "true";
    module.configs.push_back(triggerMode);

    pl::modmenu::ConfigEntry keybind{};
    keybind.key = "reroll_keybind";
    keybind.displayName = "Keyboard / Mouse Keybind (when button is off)";
    keybind.type = pl::modmenu::ConfigType::Keybind;
    keybind.defaultValue = "F7";
    module.configs.push_back(keybind);

    pl::modmenu::ConfigEntry opacity{};
    opacity.key = kButtonOpacityKey;
    opacity.displayName = "Custom Button Opacity (%)";
    opacity.type = pl::modmenu::ConfigType::SliderFloat;
    opacity.defaultValue = "100";
    opacity.minValue = "0";
    opacity.maxValue = "100";
    opacity.dependsOn = kUseCustomButtonKey;
    module.configs.push_back(opacity);

    module.onToggle = onModuleToggle;
    module.onConfigChanged = onConfigChanged;
    module.onKeybind = onKeybind;

    if (!pl::modmenu::registerModule(module)) return false;

    g_buttonRegistered.store(false, std::memory_order_relaxed);
    if (g_useCustomButton.load(std::memory_order_relaxed) && !registerCustomButton()) {
        pl::modmenu::unregisterModule(kModuleId);
        return false;
    }
    return true;
}

uintptr_t resolveSig(const char *sig, const char *module) {
    return ::pl::memory::resolveSignature(sig ? std::string_view(sig) : std::string_view{},
                                          module ? std::string_view(module) : std::string_view{});
}

// Collects the executable / readable-data ranges of the game library and runs the structural scan.
struct ModuleRanges {
    std::vector<enchantscan::Range> text;
    std::vector<enchantscan::Range> data;
};

int collectRanges(struct dl_phdr_info *info, size_t, void *user) {
    auto *out = static_cast<ModuleRanges *>(user);
    if (!info->dlpi_name || !std::strstr(info->dlpi_name, "libminecraftpe.so")) return 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto &ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_R)) continue;
        enchantscan::Range r{info->dlpi_addr + ph.p_vaddr, info->dlpi_addr + ph.p_vaddr + ph.p_memsz};
        if (ph.p_flags & PF_X) out->text.push_back(r);
        else out->data.push_back(r);
    }
    return 1;
}

bool scanForUpdateFunction() {
    ModuleRanges ranges;
    dl_iterate_phdr(collectRanges, &ranges);
    if (ranges.text.empty() || ranges.data.empty()) return false;
    {
        size_t total = 0;
        for (const auto &r : ranges.text) total += r.end - r.begin;
        g_buildTag = std::to_string(total) + ":" + kModVersion;
    }

    const uintptr_t slot0 = pl::memory::resolveVtableFunction("26PlayerEnchantOptionsPacket", 0, "libminecraftpe.so");
    const uintptr_t slot1 = pl::memory::resolveVtableFunction("26PlayerEnchantOptionsPacket", 1, "libminecraftpe.so");
    if (!slot0 || !slot1) return false;

    enchantscan::Result r;
    if (!enchantscan::find(ranges.text, ranges.data, slot0, slot1, r)) return false;
    g_addrUpdate = r.function;
    g_modelPlayerOffset = r.modelPlayerOffset;
    g_seedOffset = r.seedOffset;
    g_foundBy = "structure scan";
    return true;
}

void unregisterUi() {
    unregisterCustomButton();
    pl::modmenu::unregisterModule(kModuleId);
}

// Re-registers the HUD button when the counters change so the label stays current.
void startLabelThread() {
    if (g_labelThreadRun.exchange(true)) return;
    std::thread([] {
        uint32_t lastReq = g_requested.load(), lastApp = g_applied.load();
        while (g_labelThreadRun.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            const uint32_t req = g_requested.load(), app = g_applied.load();
            if (req == lastReq && app == lastApp) continue;
            lastReq = req;
            lastApp = app;
            if (!g_useCustomButton.load(std::memory_order_relaxed) || !g_lifecycleEnabled.load(std::memory_order_relaxed)) continue;
            unregisterCustomButton();
            registerCustomButton();
        }
    }).detach();
}

} // namespace

namespace rerolls {

// The game's "update options" function for the enchanting table model (x0 = model).
// The target tail-calls a virtual function and returns its x0 result. Preserve that
// general-purpose return register instead of declaring the hook void and discarding it.
LL_STATIC_HOOK(RerollsUpdate, memory::HookPriority::Normal, g_addrUpdate, "libminecraftpe.so", uintptr_t, void *model) {
    g_model.store(model, std::memory_order_release);
    maybeDisarmGuard();
    static std::atomic<int> seen{0};
    if (seen.fetch_add(1, std::memory_order_relaxed) < 8) {
        logInfo("Rerolls: options function ran (pending seed " + std::to_string(g_pendingSeed.load()) + ")");
    }
    if (featureOn()) {
        const int32_t seed = g_pendingSeed.exchange(0, std::memory_order_acq_rel);
        if (seed != 0 && !writeSeed(modelPlayer(model), seed)) {
            g_pendingSeed.store(seed, std::memory_order_release); // try again next time
        }
    }
    armGuard();
    const uintptr_t result = origin(model);
    if (g_armedAtMs.load(std::memory_order_relaxed) == 0 && g_guardArmed.load()) {
        g_armedAtMs.store(nowMs(), std::memory_order_relaxed);
        // The hook survived its first call. If the game is still alive a few seconds later, trust it.
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(8));
            disarmGuard();
        }).detach();
    }
    return result;
}

// Model destructors: forget the pointer before the object goes away.
LL_STATIC_HOOK(RerollsDtor0, memory::HookPriority::Normal, g_addrDtor0, "libminecraftpe.so", void, void *model) {
    void *expected = model;
    g_model.compare_exchange_strong(expected, nullptr);
    origin(model);
}

LL_STATIC_HOOK(RerollsDtor1, memory::HookPriority::Normal, g_addrDtor1, "libminecraftpe.so", void, void *model) {
    void *expected = model;
    g_model.compare_exchange_strong(expected, nullptr);
    origin(model);
}

// If the table is open for this player and a reroll is pending, redo the offers right now.
// Runs inside the player's own tick, i.e. on the thread that owns the model.
static void refreshIfOpen(void *player) {
    maybeDisarmGuard();
    if (!featureOn() || !g_trackingOk.load(std::memory_order_relaxed)) return;
    if (g_pendingSeed.load(std::memory_order_acquire) == 0) return;

    void *model = g_model.load(std::memory_order_acquire);
    if (!model || modelPlayer(model) != player) return;

    const int32_t seed = g_pendingSeed.exchange(0, std::memory_order_acq_rel);
    if (seed == 0) return;
    if (!writeSeed(player, seed)) {
        g_pendingSeed.store(seed, std::memory_order_release);
        return;
    }
    RerollsUpdate::origin(model); // regenerate and resend the offers
}

LL_TYPED_HOOK(RerollsServerTick, memory::HookPriority::Normal, Actor, g_addrServerTick, "libminecraftpe.so", void) {
    refreshIfOpen(this);
    origin();
}

LL_TYPED_HOOK(RerollsLocalTick, memory::HookPriority::Normal, Actor, g_addrLocalTick, "libminecraftpe.so", void) {
    refreshIfOpen(this);
    origin();
}

// Installs every hook that can be installed and ALWAYS registers the Mod Menu entry + button.
// Done straight from enable() (like the official example), not from a game-function hook, so it does
// not depend on version-specific virtual-function positions.
static void installAndRegister() {
    auto &self = Rerolls::getInstance().getSelf();

    // Each hook is optional: the module and button are ALWAYS registered so the Mod Menu shows what worked.
    if (g_buildTag.empty()) g_buildTag = std::string("unknown:") + kModVersion;
    const bool blocked = g_addrUpdate != 0 && guardBlocksHook();
    if (blocked) {
        self.getLogger().error("Rerolls: options hook kept OFF - a previous run crashed inside it on this game build");
    }
    const bool update = !blocked && g_addrUpdate != 0 && RerollsUpdate::hook() == 0;
    g_updateHooked.store(update, std::memory_order_relaxed);
    const bool serverTick = g_addrServerTick != 0 && RerollsServerTick::hook() == 0;
    const bool localTick = g_addrLocalTick != 0 && RerollsLocalTick::hook() == 0;
    const bool dtors = g_addrDtor0 != 0 && g_addrDtor1 != 0 && RerollsDtor0::hook() == 0 && RerollsDtor1::hook() == 0;
    g_trackingOk.store(update && serverTick && localTick && dtors, std::memory_order_relaxed);

    g_status = std::string("offers hook ") + (update ? ("OK via " + g_foundBy) : std::string(blocked ? "OFF (crashed before)" : "MISSING")) + ", instant refresh " +
               (g_trackingOk.load() ? "ON" : "OFF") + ", reroll " +
               (update ? "ENABLED" : "DISABLED (game version differs from the one this build targets)") + " [update=" + (update ? "1" : "0") +
               " seedOff=0x" + [&] { char b[16]; std::snprintf(b, sizeof(b), "%X", (unsigned) g_seedOffset); return std::string(b); }() + " srv=" + (serverTick ? "1" : "0") + " loc=" + (localTick ? "1" : "0") + " dtor=" + (dtors ? "1" : "0") + "]";
    if (!update) {
        self.getLogger().error("Rerolls: could not hook the enchanting options function (game version differs?)");
    }
    self.getLogger().info("Rerolls: {}", g_status);

    if (!registerUi()) {
        self.getLogger().error("Failed to register Rerolls mod-menu controls");
    } else {
        self.getLogger().info("Rerolls enabled");
        startLabelThread();
    }
}

Rerolls &Rerolls::getInstance() {
    static Rerolls instance;
    return instance;
}

Rerolls::Rerolls() : mSelf(*ll::mod::NativeMod::current()) {}

bool Rerolls::load() {
    getSelf().getLogger().info("Loading...");
    g_lifecycleEnabled.store(true, std::memory_order_relaxed);
    g_moduleEnabled.store(true, std::memory_order_relaxed);
    g_pendingSeed.store(0, std::memory_order_relaxed);
    g_model.store(nullptr, std::memory_order_relaxed);
    g_trackingOk.store(false, std::memory_order_relaxed);

    g_addrUpdate = 0;
    if (!scanForUpdateFunction()) {
        g_addrUpdate = resolveSig("FD 7B BA A9 FC 6F 01 A9 FA 67 02 A9 F8 5F 03 A9 F6 57 04 A9 F4 4F 05 A9 FD 03 00 91 FF 43 2D D1 56 D0 3B D5 F3 03 00 AA C8 16 40 F9 A8 03 1F F8", "libminecraftpe.so");
        if (g_addrUpdate != 0) g_foundBy = "signature";
    }
    g_addrServerTick = resolveSig("FF 83 03 D1 FD 7B 09 A9 F9 53 00 F9 F8 5F 0B A9 F6 57 0C A9 F4 4F 0D A9 FD 43 02 91 57 D0 3B D5 F3 03 00 AA 00 20 00 91", "libminecraftpe.so");
    // LocalPlayer tick.
    g_addrLocalTick = resolveSig(
        "? ? ? FC ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 ? ? ? D1 54 D0 3B D5 F3 03 00 AA ? ? ? F9 ? ? ? F8 ? ? ? 39",
        "libminecraftpe.so");
    g_addrDtor0 = resolveSig("FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA 00 C0 40 F9 ? ? ? ? 08 41 10 91 69 82 05 91 1F 00 09 EB 68 02 00 F9 ? ? ? ? ? ? ? ? 08 05 80 52 ? ? ? ? 08 04 80 52 E0 03 09 AA 09 00 40 F9 28 69 68 F8 00 01 3F D6 61 A2 40 F9 ? ? ? ? 60 02 05 91 ? ? ? ? 60 A2 40 F9 ? ? ? ? E0 03 13 AA F3 0B 40 F9 FD 7B C2 A8", "libminecraftpe.so");
    g_addrDtor1 = resolveSig("FD 7B BE A9 F3 0B 00 F9 FD 03 00 91 F3 03 00 AA 00 C0 40 F9 ? ? ? ? 08 41 10 91 69 82 05 91 1F 00 09 EB 68 02 00 F9 ? ? ? ? ? ? ? ? 08 05 80 52 ? ? ? ? 08 04 80 52 E0 03 09 AA 09 00 40 F9 28 69 68 F8 00 01 3F D6 61 A2 40 F9 ? ? ? ? 60 02 05 91 ? ? ? ? 60 A2 40 F9 ? ? ? ? E0 03 13 AA ? ? ? ? E0 03 13 AA", "libminecraftpe.so");
    return true;
}

bool Rerolls::enable() {
    getSelf().getLogger().info("Enabling...");
    if (g_addrUpdate == 0) {
        getSelf().getLogger().error("Enchanting options function not found (game version changed?)");
    }
    installAndRegister();
    return true;
}

bool Rerolls::disable() {
    getSelf().getLogger().info("Disabling...");
    g_lifecycleEnabled.store(false, std::memory_order_relaxed);
    g_moduleEnabled.store(false, std::memory_order_relaxed);
    g_trackingOk.store(false, std::memory_order_relaxed);
    g_labelThreadRun.store(false, std::memory_order_relaxed);
    g_updateHooked.store(false, std::memory_order_relaxed);
    disarmGuard();
    unregisterUi();

    RerollsLocalTick::unhook();
    RerollsServerTick::unhook();
    RerollsDtor1::unhook();
    RerollsDtor0::unhook();
    RerollsUpdate::unhook();
    g_model.store(nullptr, std::memory_order_relaxed);
    return true;
}

bool Rerolls::unload() {
    getSelf().getLogger().info("Unloading...");
    return true;
}

} // namespace rerolls
