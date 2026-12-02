// Battery levels of connected wireless audio gear (Bluetooth headphones and speakers) for the status bar.
// A background poller reads them about once a minute, since the system query walks the device tree;
// the UI thread only ever reads the last formatted line. Reading is per platform: battery_win.cpp asks
// SetupAPI for the Bluetooth battery property, linux/battery.cpp asks BlueZ over the system bus.
#pragma once
#include <string>
#include <vector>

namespace battery {

struct Device {
    std::wstring name;
    int percent = -1;  // 0-100
};

// Blocking: one pass over the connected devices that report a level. Runs on the poller's thread.
std::vector<Device> Read();

// "WH-1000XM4 battery 80%", several joined by bullets; long names are cut, duplicates dropped.
std::wstring Format(const std::vector<Device>& devices);
// The same levels without names, "80%" or "80%, 55%": what the status bar shows when the window is
// too narrow for the full line, so the level isn't the part that gets cut (status_line.h).
std::wstring FormatLevels(const std::vector<Device>& devices);

// Starts or stops the poller; cheap to call on every status tick.
void Watch(bool on);
// The latest read: empty when off, nothing reports a level, or the first read hasn't finished.
std::vector<Device> Latest();

}  // namespace battery
