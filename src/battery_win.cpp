// Bluetooth battery levels on Windows (battery.h). Windows keeps the level a headset reports (the
// hands-free profile's battery indicator, or an LE device's battery service) as a device property on
// the Bluetooth profile node; Settings' Bluetooth page reads the same one. SetupAPI is already linked
// (and delay-loaded) for the HID headsets, so this adds no import.
#include "battery.h"
#include <windows.h>
#include <setupapi.h>
#include <devpropdef.h>
#include <cwchar>
#include <initializer_list>

namespace battery {
namespace {

// Written out instead of pulling in devpkey.h with INITGUID, which headsets.cpp already does.
constexpr DWORD kIdLength = 256;  // cfgmgr32.h's MAX_DEVICE_ID_LEN is 200
constexpr DEVPROPKEY kBatteryLevel{{0x104EA319, 0x6EE2, 0x4701, {0xBD, 0x47, 0x8D, 0xDB, 0xF4, 0x25, 0xBB, 0xE5}}, 2};
constexpr DEVPROPKEY kConnected{{0x83DA6326, 0x97A6, 0x4088, {0x94, 0x53, 0xA1, 0x92, 0x3F, 0x57, 0x3B, 0x29}}, 15};
constexpr DEVPROPKEY kParent{{0x4340A6C5, 0x93FA, 0x4706, {0x97, 0x2C, 0x7B, 0x64, 0x80, 0x08, 0xA5, 0xA7}}, 8};
constexpr DEVPROPKEY kFriendlyName{{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};
constexpr DEVPROPKEY kName{{0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 10};

int Level(HDEVINFO set, SP_DEVINFO_DATA& dev) {
    DEVPROPTYPE type = 0;
    BYTE buf[8]{};
    DWORD size = 0;
    if (!SetupDiGetDevicePropertyW(set, &dev, &kBatteryLevel, &type, buf, sizeof(buf), &size, 0)) return -1;
    if (type == DEVPROP_TYPE_BYTE && size >= 1) return buf[0];
    if (type == DEVPROP_TYPE_UINT32 && size >= 4) return (int)*(const UINT32*)buf;
    return -1;
}

std::wstring Text(HDEVINFO set, SP_DEVINFO_DATA& dev, const DEVPROPKEY& key) {
    DEVPROPTYPE type = 0;
    wchar_t buf[512]{};
    if (!SetupDiGetDevicePropertyW(set, &dev, &key, &type, (BYTE*)buf, sizeof(buf) - sizeof(wchar_t), nullptr, 0) ||
        type != DEVPROP_TYPE_STRING)
        return {};
    return buf;
}

// -1 when the node doesn't say, which counts as connected: the node being present is the main test.
int Connected(HDEVINFO set, SP_DEVINFO_DATA& dev) {
    DEVPROPTYPE type = 0;
    DEVPROP_BOOLEAN value = DEVPROP_FALSE;
    if (!SetupDiGetDevicePropertyW(set, &dev, &kConnected, &type, (BYTE*)&value, sizeof(value), nullptr, 0) ||
        type != DEVPROP_TYPE_BOOLEAN)
        return -1;
    return value != DEVPROP_FALSE;
}

// The device a profile node belongs to ("BTHENUM\DEV_..." or "BTHLE\DEV_..."), whose name is the one
// people know; a node that is itself the device answers for itself.
bool IsDeviceNode(const std::wstring& id) {
    size_t slash = id.find(L'\\');
    return slash != std::wstring::npos && _wcsnicmp(id.c_str() + slash + 1, L"DEV_", 4) == 0;
}

}  // namespace

std::vector<Device> Read() {
    std::vector<Device> out;
    std::vector<std::wstring> owners;
    for (const wchar_t* enumerator : {L"BTHENUM", L"BTHLE", L"BTHLEDEVICE"}) {
        HDEVINFO set = SetupDiGetClassDevsW(nullptr, enumerator, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
        if (set == INVALID_HANDLE_VALUE) continue;
        SP_DEVINFO_DATA dev{sizeof(dev)};
        for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); ++i) {
            const int level = Level(set, dev);
            if (level < 0 || level > 100) continue;
            wchar_t idBuf[kIdLength]{};
            if (!SetupDiGetDeviceInstanceIdW(set, &dev, idBuf, kIdLength, nullptr)) continue;
            std::wstring id = idBuf, owner = id, name;
            int connected = Connected(set, dev);
            if (IsDeviceNode(id)) {
                name = Text(set, dev, kFriendlyName);
                if (name.empty()) name = Text(set, dev, kName);
            } else if (std::wstring parent = Text(set, dev, kParent); !parent.empty()) {
                owner = parent;
                HDEVINFO one = SetupDiCreateDeviceInfoList(nullptr, nullptr);
                SP_DEVINFO_DATA p{sizeof(p)};
                if (one != INVALID_HANDLE_VALUE && SetupDiOpenDeviceInfoW(one, parent.c_str(), nullptr, 0, &p)) {
                    name = Text(one, p, kFriendlyName);
                    if (name.empty()) name = Text(one, p, kName);
                    if (connected < 0) connected = Connected(one, p);
                }
                if (one != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(one);
            }
            if (connected == 0) continue;  // paired and remembered, but not here now
            if (name.empty()) name = Text(set, dev, kFriendlyName);
            if (name.empty()) name = Text(set, dev, kName);
            bool dup = false;
            for (const std::wstring& o : owners) dup = dup || _wcsicmp(o.c_str(), owner.c_str()) == 0;
            if (dup) continue;
            owners.push_back(owner);
            out.push_back({name, level});
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    return out;
}

}  // namespace battery
