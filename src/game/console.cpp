#include "game/console.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <vector>

#include "xdk/hle.h"

using namespace kernel;

namespace {

// UGameEngine::Exec(const TCHAR* cmd, FOutputDevice& ar), thiscall on its FExec base at engine +0x2C
constexpr uint32_t kEngineExec = 0x1CEB87, kEngineFExec = 0x2C;
// UPlayer::Exec, slot 0 of the viewport's FExec base at +0x30
constexpr uint32_t kViewportFExec = 0x30;
// an output device whose Serialize (sub_000EE9D1, ret 8) does nothing; commands get it and their output is
// read in that Serialize
constexpr uint32_t kNullOutput = 0x5B57F0;
constexpr size_t kMaxChars = 200;

struct Command {
    std::string text;
    game::Route route;
};

std::mutex g_lock;
std::vector<Command> g_queue;
std::vector<std::string> g_output;  // under g_lock
bool g_running = false;              // game thread

void Print(std::string line) {
    std::lock_guard lock(g_lock);
    if (g_output.size() < 1000) g_output.push_back(std::move(line));
}

}  // namespace

// FOutputDevice::Serialize(const TCHAR* text, EName event), thiscall; the same ret 8 body serves other classes,
// so only the null device during a command counts
X86_EXTERN_FUNC(__imp__sub_000EE9D1);
X86_FUNC(sub_000EE9D1) {
    if (g_running && ctx.ecx == R32(kNullOutput)) {
        std::string line;
        for (uint32_t p = R32(ctx.esp + 4), n = 0; p && n < 512; p += 2, n++) {
            uint16_t c = R16(p);
            if (!c) break;
            line += c < 0x80 ? char(c) : '?';
        }
        Print(std::move(line));
    }
    __imp__sub_000EE9D1(ctx, base);
}

namespace game {

const std::vector<LevelList>& Levels() {
    static const std::vector<LevelList> kLevels = {
        {"SOLO",
         {"x01_Iceland_a", "x01_iceland_b", "x02_prison_a", "x02_prison_b", "x04_moneytrain_a", "x04_moneytrain_b",
          "x05_hq2_r", "x06_cozumel_a", "x06_cozumel_b", "x08_okhotsk_a", "x08_okhotsk_b", "x10_kinshasa_a",
          "x10_kinshasa_b", "x11_hq5_r", "x12_ny_a", "x12_ny_b", "x12_ny_c"}},
        {"CO-OP",
         {"x01_coop_ice_a", "x01_coop_ice_b", "x01_coop_ice_c", "x01_coop_ice_d", "x01_coop_ice_e", "x02_coop_pris_a",
          "x02_coop_pris_b", "x02_coop_pris_c", "x02_coop_pris_d", "x02_coop_pris_e", "x03_coop_kin_a", "x03_coop_kin_b",
          "x03_coop_kin_c", "x03_coop_kin_f"}},
    };
    return kLevels;
}

void QueueCommand(std::string command, Route route) {
    std::lock_guard lock(g_lock);
    g_queue.push_back({std::move(command), route});
}

std::vector<std::string> TakeOutput() {
    std::lock_guard lock(g_lock);
    std::vector<std::string> out;
    out.swap(g_output);
    return out;
}

// SCDA_CONSOLE="<seconds>:<command>;<seconds>:<command>": a test run's commands, by the time since the first call
static void TimedCommands() {
    static std::string rest = [] {
        const char* e = std::getenv("SCDA_CONSOLE");
        return std::string(e ? e : "");
    }();
    if (rest.empty()) return;
    static const auto start = std::chrono::steady_clock::now();
    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < std::atof(rest.c_str())) return;
    size_t end = std::min(rest.find(';'), rest.size()), colon = rest.find(':');
    if (colon < end) QueueCommand(rest.substr(colon + 1, end - colon - 1));
    rest.erase(0, std::min(end + 1, rest.size()));
#ifndef _WIN32
    setenv("SCDA_CONSOLE", rest.c_str(), 1);  // the game starts itself anew for a level opened from its menus
#endif
}

void RunCommands(X86Context& ctx, uint32_t engine, uint32_t viewport) {
    TimedCommands();
    std::vector<Command> commands;
    {
        std::lock_guard lock(g_lock);
        commands.swap(g_queue);
    }
    uint32_t esp = ctx.esp;
    for (const Command& command : commands) {
        // the wide string goes below the stack pointer, the call below it
        uint32_t text = (esp - 0x40 - uint32_t(kMaxChars + 1) * 2) & ~0xFu;
        size_t n = std::min(command.text.size(), kMaxChars);
        for (size_t i = 0; i < n; i++) W16(text + uint32_t(i) * 2, uint8_t(command.text[i]));
        W16(text + uint32_t(n) * 2, 0);
        LOGI("console: %s", command.text.c_str());
        ctx.esp = text - 0x10;
        uint32_t fn = kEngineExec;
        ctx.ecx = engine + kEngineFExec;
        if (command.route == Route::Player) {
            ctx.ecx = viewport + kViewportFExec;
            fn = R32(R32(ctx.ecx));
        }
        g_running = true;
        uint32_t handled = CallGuest(ctx, fn, {text, R32(kNullOutput)});
        g_running = false;
        ctx.esp = esp;
        if (!handled) Print("unrecognized command: " + command.text);
    }
}

}  // namespace game
