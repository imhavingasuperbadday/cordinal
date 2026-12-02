// The battery poller and its status-bar line, shared by Windows and Linux (battery.h).
#include "battery.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace battery {

std::wstring Format(const std::vector<Device>& devices) {
    std::wstring out;
    std::vector<std::wstring> seen;
    for (const Device& d : devices) {
        if (d.percent < 0 || d.percent > 100) continue;
        std::wstring name = d.name.empty() ? L"Headphones" : d.name;
        if (name.size() > 32) name = name.substr(0, 31) + L"\x2026";
        if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
        seen.push_back(name);
        if (!out.empty()) out += L"  \x2022  ";
        out += name + L" battery " + std::to_wstring(d.percent) + L"%";
    }
    return out;
}

// Drops exactly the devices Format drops, so the two lines always list the same levels.
std::wstring FormatLevels(const std::vector<Device>& devices) {
    std::wstring out;
    std::vector<std::wstring> seen;
    for (const Device& d : devices) {
        if (d.percent < 0 || d.percent > 100) continue;
        std::wstring name = d.name.empty() ? L"Headphones" : d.name;
        if (name.size() > 32) name = name.substr(0, 31) + L"\x2026";
        if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
        seen.push_back(name);
        out += (out.empty() ? L"" : L", ") + std::to_wstring(d.percent) + L"%";
    }
    return out;
}

namespace {

// Lives as long as its thread does, so stopping never has to wait on a slow device query.
struct Poller {
    std::mutex mx;
    std::condition_variable wake;
    bool stop = false;
    std::vector<Device> devices;
};

std::mutex g_mx;  // guards g_poller itself; the UI thread is the only caller, but tests may not be
std::shared_ptr<Poller> g_poller;

constexpr auto kInterval = std::chrono::seconds(60);

}  // namespace

void Watch(bool on) {
    std::lock_guard lock(g_mx);
    if (on == (g_poller != nullptr)) return;
    if (!on) {
        {
            std::lock_guard inner(g_poller->mx);
            g_poller->stop = true;
        }
        g_poller->wake.notify_all();
        g_poller.reset();
        return;
    }
    g_poller = std::make_shared<Poller>();
    std::thread([p = g_poller] {
        std::unique_lock lock(p->mx);
        while (!p->stop) {
            lock.unlock();
            std::vector<Device> devices = Read();
            lock.lock();
            if (p->stop) break;
            p->devices = std::move(devices);
            p->wake.wait_for(lock, kInterval, [&] { return p->stop; });
        }
    }).detach();
}

std::vector<Device> Latest() {
    std::shared_ptr<Poller> p;
    {
        std::lock_guard lock(g_mx);
        p = g_poller;
    }
    if (!p) return {};
    std::lock_guard lock(p->mx);
    return p->devices;
}

}  // namespace battery
