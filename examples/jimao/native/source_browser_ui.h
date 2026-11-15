#pragma once

#include "source_frame.h"
#include "source_input.h"
#include "source_mission.h"

namespace arp::jimao::native {
enum class SourceMenuAction { Deploy, Resume, Restart, Retry, Redeploy, Click, Hover };
enum class SourceQuality { Auto, Low, Medium, High, Ultra };

struct SourceSettings {
    SourceQuality quality = SourceQuality::Auto;
    double sensitivity = 1, volume = .8, fieldOfView = 74;
    bool invert = false;
};

class SourceMenuServices {
public:
    virtual ~SourceMenuServices() = default;
    virtual void menuAction(SourceMenuAction) = 0;
    virtual void settingsChanged(const SourceSettings&) = 0;
};

struct SourceUIBudget {
    std::size_t yamlBytes, textBytes;
    unsigned radioLines;
};

// hM/pM display state. The browser adapter only executes DOM operations; native
// code owns HUD projection, timers, typewriting, settings and action dispatch.
class SourceBrowserUI final {
public:
    SourceBrowserUI(std::string_view yaml, SourceUIBudget, SourceInput&, SourceMenuServices&);
    ~SourceBrowserUI();
    void menu(MissionMenu);
    bool closePanel();
    void location(bool);
    void show(bool);
    void objective(std::string_view);
    void relays(unsigned, unsigned);
    void prompt(std::optional<std::string_view>, double progress = 0);
    void markers(std::span<const MissionMarker>);
    void radio(std::string_view, double);
    void clearRadio();
    void message(std::string_view, double);
    void warning(std::string_view, double);
    void reset();
    void hit(bool killed, bool weak);
    void killed(EnemyKind);
    void damage(core::Vec3);
    void dead(double, unsigned, unsigned);
    void debrief(const MissionDebrief&);
    void update(double, const SourcePlayer&, const SourceWeapon&, const SourceFrameInput&);

    const SourceSettings& settings() const { return settings_; }

    static void boot(std::string_view, double progress, bool finished = false);
    static void fatal(std::string_view);
    void event(std::string_view kind, std::string_view value, double number);

private:
    struct RadioLine {
        core::pmr::String text{&core::defaultCpuMemoryResource()};
        double seconds = 0;
    };

    struct Arc {
        core::Vec3 position;
        double life = 0;
    };

    void settings();
    void panel(std::string_view);
    void typewrite(
        std::string_view, double rate, double delta, double& time, std::string_view selector);
    SourceUIBudget budget_;
    SourceInput& input_;
    SourceMenuServices& services_;
    SourceSettings settings_;
    core::pmr::String objective_{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<RadioLine> radio_{&core::defaultCpuMemoryResource()};
    std::array<MissionMarker, 4> markers_{};
    unsigned markerCount_ = 0, radioHead_ = 0, radioCount_ = 0;
    bool radioActive_ = false, visible_ = false, panelOpen_ = false;
    double objectiveTime_ = 0, radioTime_ = 0, radioHold_ = 0, messageTime_ = 0, warningTime_ = 0;
    std::array<Arc, 4> arcs_{};
    std::array<double, 4> feedLife_{};
    unsigned feedNext_ = 0, lastFeed_ = 0;
    std::uint64_t frame_ = 0, lastKillFrame_ = UINT64_MAX;
};
} // namespace arp::jimao::native
