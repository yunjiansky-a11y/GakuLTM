#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>
namespace Stage2 {
constexpr unsigned lighting = 0x13; // Light, EquipmentController, Gobo (RoarTimeline)
constexpr unsigned outputs = 0x0a; // Local and Beam (NativeStageEquipment)
struct Flags {
    unsigned available{}, enabled{}, groups{}, activeGroups{};
    unsigned conflicts() const { return available & enabled & lighting; }
    bool suppressed() const { return (groups & outputs & ~activeGroups) != 0; }
};
inline bool candidate(std::string_view path, int kind) {
    return (kind==0 || kind==2) && path.starts_with("RealLight/") && path.size()>10;
}
struct Scene {
    int handle{};
    bool ambiguous{};
    void observe(int scene, int owner) {
        if (!scene || scene==owner) return;
        if (handle && scene!=handle) ambiguous=true;
        handle=scene;
    }
    int unique() const { return ambiguous?0:handle; }
};
// Advance between sparse web snapshots only. Pause, repeated stale samples,
// looping, seeking and frame-by-frame capture must not advance indefinitely.
struct Clock {
    double position{}, speed{};
    std::uint64_t anchor{};
    bool running{};
    void sample(double raw,double rate,bool play,std::uint64_t now) {
        if (!running || raw!=position || speed!=rate || !play) anchor=now;
        running=play; position=raw; speed=rate;
    }
    double at(std::uint64_t now,double length) const {
        const double elapsed=running && now>anchor ? std::min(0.400, (now-anchor)*.001) : 0.;
        const double value=std::max(0.,position+elapsed*speed);
        return length>0?std::min(length,value):value;
    }
};
}
