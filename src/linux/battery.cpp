// Bluetooth battery levels on Linux (battery.h): BlueZ publishes a connected device's level as
// org.bluez.Battery1.Percentage beside its org.bluez.Device1, so one GetManagedObjects call on the
// system bus gives every name, connection state and level at once. No BlueZ (or no system bus) is
// simply nothing to show.
#include "battery.h"
#include "dbus.h"
#include "library.h"  // FromUtf8
#include <string_view>

namespace battery {

std::vector<Device> Read() {
    using namespace lx::dbus;
    std::vector<Device> out;
    std::unique_ptr<Bus> bus = Bus::OpenSystem();
    if (!bus) return out;
    auto reply = bus->CallSync({"org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects"}, "", {}, 2000);
    if (!reply || reply->type != kReturn || reply->sig != "a{oa{sa{sv}}}") return out;
    Reader r = reply->Body();
    for (size_t objects = r.Open(8); r.In(objects);) {
        r.Struct();
        r.O();
        std::string name, alias;
        bool device = false, connected = false;
        int percent = -1;
        for (size_t ifaces = r.Open(8); r.In(ifaces);) {
            r.Struct();
            const std::string_view iface = r.S();
            for (size_t props = r.Open(8); r.In(props);) {
                r.Struct();
                const std::string_view key = r.S();
                const std::string_view sig = r.G();
                if (iface == "org.bluez.Device1" && sig == "s" && (key == "Name" || key == "Alias"))
                    (key == "Name" ? name : alias) = std::string(r.S());
                else if (iface == "org.bluez.Device1" && sig == "b" && key == "Connected")
                    connected = r.B();
                else if (iface == "org.bluez.Battery1" && sig == "y" && key == "Percentage")
                    percent = r.Y();
                else
                    r.Skip(sig);
                device = device || iface == "org.bluez.Device1";
            }
        }
        if (!r.ok()) break;
        if (!device || !connected || percent < 0 || percent > 100) continue;
        out.push_back({FromUtf8(!alias.empty() ? alias : name), percent});
    }
    return out;
}

}  // namespace battery
