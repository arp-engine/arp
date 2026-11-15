#include "source_browser_ui.h"

#include "core/encoding/yaml_contract.h"
#include "core/text/utf8_cursor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <emscripten.h>

namespace arp::jimao::native {
namespace {
// clang-format off
EM_JS(void, domMount, (const char* menu,unsigned size,const char* hud,unsigned hudSize), {
 const root=document.getElementById('ui');root.innerHTML=UTF8ToString(hud,hudSize);const m=document.createElement('div');m.className='menu';m.dataset.screen='none';m.innerHTML=UTF8ToString(menu,size);root.appendChild(m);
 const dispatch=(kind,value,number=0)=>{const k=stringToNewUTF8(kind),v=stringToNewUTF8(value);try{Module._jimao_ui_event(k,v,number);}finally{_free(k);_free(v);}};
 m.addEventListener('click',e=>{const b=e.target.closest('button');if(!b||!m.contains(b))return;dispatch('click',b.dataset.q?'q:'+b.dataset.q:b.dataset.tab?'tab:'+b.dataset.tab:b.dataset.act||'');});
 m.addEventListener('mouseover',e=>{const b=e.target.closest('button');if(b&&e.relatedTarget&&!b.contains(e.relatedTarget))dispatch('hover','');});
 m.addEventListener('input',e=>{if(e.target.tagName==='INPUT')dispatch('setting',e.target.id,Number(e.target.value));});
 m.addEventListener('keydown',e=>{if(e.code==='Escape'&&!m.querySelector('.panel').hidden){dispatch('click','close-panel');e.stopPropagation();e.preventDefault();}if(e.code==='Tab'&&!m.querySelector('.panel').hidden){const f=[...m.querySelectorAll('.panel button,.panel input')].filter(x=>x.offsetParent!==null);if(f.length){if(e.shiftKey&&document.activeElement===f[0]){f.at(-1).focus();e.preventDefault();}else if(!e.shiftKey&&document.activeElement===f.at(-1)){f[0].focus();e.preventDefault();}}}});
});
EM_JS(void, domText, (const char* selector,const char* text,unsigned length), {const n=document.querySelector(UTF8ToString(selector));if(!n)throw Error('JIMAO-UI-NODE:'+UTF8ToString(selector));const t=UTF8ToString(text,length);if(n.textContent!==t)n.textContent=t;});
EM_JS(void, domHtml, (const char* selector,const char* text,unsigned length), {const n=document.querySelector(UTF8ToString(selector));if(!n)throw Error('JIMAO-UI-NODE');n.innerHTML=UTF8ToString(text,length);});
EM_JS(void, domToggle, (const char* selector,const char* name,int enabled), {const n=document.querySelector(UTF8ToString(selector));if(!n)throw Error('JIMAO-UI-NODE');n.classList.toggle(UTF8ToString(name),!!enabled);});
EM_JS(void, domStyle, (const char* selector,const char* property,const char* value), {const n=document.querySelector(UTF8ToString(selector));if(!n)throw Error('JIMAO-UI-NODE');n.style.setProperty(UTF8ToString(property),UTF8ToString(value));});
EM_JS(void, domAttribute, (const char* selector,const char* attribute,const char* value), {const n=document.querySelector(UTF8ToString(selector));if(!n)throw Error('JIMAO-UI-NODE');n.setAttribute(UTF8ToString(attribute),UTF8ToString(value));});
EM_JS(void, domHidden, (const char* selector,int hidden), {const n=document.querySelector(UTF8ToString(selector));if(!n)throw Error('JIMAO-UI-NODE');n.hidden=!!hidden;});
EM_JS(void, domValue, (const char* selector,double value), {document.querySelector(UTF8ToString(selector)).value=value;});
EM_JS(double, domCompassWidth, (), {return document.querySelector('.h-compass').clientWidth;});
EM_JS(unsigned, domWidth, (), {return innerWidth;});
EM_JS(unsigned, domHeight, (), {return innerHeight;});
EM_JS(void, domFocus, (const char* selector), {const n=document.querySelector(UTF8ToString(selector));if(n)n.focus({preventScroll:true});});
EM_JS(void, domHit, (int kind,double scale,unsigned duration), {const n=document.querySelector('.h-hit');n.className='h-hit '+['hit','weak','kill'][kind];n.animate([{opacity:1,transform:'translate(-50%,-50%) scale('+scale+')'},{opacity:1,transform:'translate(-50%,-50%) scale(1)',offset:.35},{opacity:0,transform:'translate(-50%,-50%) scale(.92)'}],{duration,easing:'ease-out'});});
EM_JS(void, domFullscreen, (), {if(document.fullscreenElement)document.exitFullscreen();else document.getElementById('app').requestFullscreen().catch(e=>console.error('JIMAO-UI-FULLSCREEN',e));});
EM_JS(int, loadSettings, (char* buffer,unsigned capacity), {const s=localStorage.getItem('jimao.arp.settings.v1');if(s===null)return 0;const size=lengthBytesUTF8(s);if(size>=capacity)return -1;stringToUTF8(s,buffer,capacity);return size;});
EM_JS(void, storeSettings, (const char* text,unsigned length), {localStorage.setItem('jimao.arp.settings.v1',UTF8ToString(text,length));});
EM_JS(void, domRestart, (const char* selector), {const n=document.querySelector(UTF8ToString(selector));n.classList.remove('on');void n.offsetWidth;n.classList.add('on');});
EM_JS(void, domWeak, (const char* selector), {const n=document.querySelector(UTF8ToString(selector));n.classList.add('weak');if(!n.querySelector('em')){const e=document.createElement('em');e.textContent='弱点命中';n.appendChild(e);}});
EM_JS(void, domFatal, (const char* message,unsigned size), {window.__fatal=UTF8ToString(message,size);});
EM_JS(int, queryQuality, (), {const value=new URLSearchParams(location.search).get('q');if(value===null)return 0;const result=['low','medium','high','ultra'].indexOf(value);return result<0?-1:result+1;});
// clang-format on
SourceBrowserUI* activeUI = nullptr;

void require(bool value, const char* id)
{
    if (!value)
        throw core::DiagnosticError(id);
}

void text(const char* selector, std::string_view value)
{
    domText(selector, value.data(), unsigned(value.size()));
}

void html(const char* selector, std::string_view value)
{
    domHtml(selector, value.data(), unsigned(value.size()));
}

template <class... T> void formatted(const char* selector, const char* format, T... args)
{
    char buffer[256];
    const int n = std::snprintf(buffer, sizeof(buffer), format, args...);
    require(n >= 0 && unsigned(n) < sizeof(buffer), "JIMAO-UI-FORMAT-BUDGET");
    text(selector, {buffer, std::size_t(n)});
}

template <class... T>
void style(const char* selector, const char* property, const char* format, T... args)
{
    char buffer[256];
    const int n = std::snprintf(buffer, sizeof(buffer), format, args...);
    require(n >= 0 && unsigned(n) < sizeof(buffer), "JIMAO-UI-FORMAT-BUDGET");
    domStyle(selector, property, buffer);
}

void timeText(const char* selector, double seconds)
{
    const auto value = unsigned(std::max(0., std::floor(seconds)));
    formatted(selector, "%02u:%02u", value / 60, value % 60);
}

std::string_view yamlText(const core::YamlContract::Node& n)
{
    require(n.is_string(), "JIMAO-UI-YAML-TEXT");
    const auto& value = n.get_value_ref<const core::YamlContract::Node::string_type&>();
    return {value.data(), value.size()};
}

constexpr std::string_view hudMarkup =
    R"HTML(<div class="hud" aria-hidden="true"><div class="h-marks"><div class="h-wm" id="wm0"><i></i><b></b><span></span></div><div class="h-wm" id="wm1"><i></i><b></b><span></span></div><div class="h-wm" id="wm2"><i></i><b></b><span></span></div><div class="h-wm" id="wm3"><i></i><b></b><span></span></div></div><div class="h-compass"><div class="h-tape-wrap"><div class="h-tape"></div></div><i class="h-needle"></i><div class="h-cmarks"><div class="h-cm" id="cm0"><i></i><b></b><span></span></div><div class="h-cm" id="cm1"><i></i><b></b><span></span></div><div class="h-cm" id="cm2"><i></i><b></b><span></span></div><div class="h-cm" id="cm3"><i></i><b></b><span></span></div></div><div class="h-heading">000</div></div><div class="h-obj"><div class="h-k">任务目标</div><div class="h-obj-t"></div><div class="h-relays"><span>中继</span><i></i><i></i><i></i><b>0/3</b></div></div><div class="h-warn"></div><div class="h-arcs"><div class="h-arc" id="arc0"></div><div class="h-arc" id="arc1"></div><div class="h-arc" id="arc2"></div><div class="h-arc" id="arc3"></div></div><div class="h-cross"><i class="c-t"></i><i class="c-b"></i><i class="c-l"></i><i class="c-r"></i><i class="c-dot"></i></div><div class="h-hit"><i></i><i></i><i></i><i></i></div><div class="h-prompt"><svg viewBox="-24 -24 48 48"><circle class="bg" r="19"/><circle class="fg" r="19" transform="rotate(-90)"/></svg><span class="h-key">E</span><span class="h-plabel"></span></div><div class="h-feed"><div class="h-fl" id="feed0"></div><div class="h-fl" id="feed1"></div><div class="h-fl" id="feed2"></div><div class="h-fl" id="feed3"></div></div><div class="h-msg"></div><div class="h-health"><div class="h-k">生命状态</div><div class="h-hp-row"><b class="h-hp-n">100</b><div class="h-hp-bar"></div></div></div><div class="h-ammo"><div class="h-cue"></div><div class="h-ammo-row"><b class="h-ammo-n">30</b><span class="h-ammo-r">150</span></div><div class="h-pips"></div><div class="h-wname">几猫九式突击步枪</div></div></div><div class="comms" role="status" aria-live="polite"><span class="comms-who">指挥中心</span><span class="comms-t"></span></div><div class="touch"><div class="t-stick"><i class="t-ring"></i><i class="t-nub"></i></div><button class="t-btn t-fire" data-a="fire" aria-label="开火"><span>开火</span></button><button class="t-btn t-ads" data-a="ads" aria-label="瞄准"><span>瞄准</span></button><button class="t-btn t-reload" data-a="reload" aria-label="换弹"><span>换弹</span></button><button class="t-btn t-jump" data-a="jump" aria-label="跳跃"><span>跳跃</span></button><button class="t-btn t-interact" data-a="interact" aria-label="交互"><span>交互</span></button><button class="t-btn t-pause" data-a="pause" aria-label="暂停"><span>暂停</span></button></div>)HTML";
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE void jimao_ui_event(
    const char* kind, const char* value, double number)
{
    try {
        require(activeUI, "JIMAO-UI-NOT-BOUND");
        activeUI->event(kind, value, number);
    } catch (const std::exception& error) {
        SourceBrowserUI::fatal(error.what());
    }
}

SourceBrowserUI::SourceBrowserUI(
    std::string_view yaml, SourceUIBudget budget, SourceInput& input, SourceMenuServices& services)
    : budget_(budget), input_(input), services_(services)
{
    require(!activeUI && yaml.size() <= budget.yamlBytes && budget.textBytes >= 256
            && budget.radioLines > 0,
        "JIMAO-UI-BUDGET");
    using Y = core::YamlContract;
    const auto n = Y::parseSingleDocument(yaml);
    Y::onlyKeys(n, {"type", "contractVersion", "sourceSha256", "menu"});
    require(yamlText(Y::required(n, "type")) == "JimaoBrowserUI"
            && Y::uint32(n, "contractVersion") == 1
            && yamlText(Y::required(n, "sourceSha256"))
                == "9e55b5200b088adaf8e1152da04efc0d3b25e236e6baf2dee96f81e23e084966",
        "JIMAO-UI-CONTRACT");
    const auto markup = yamlText(Y::required(n, "menu"));
    require(markup.find("<script") == std::string_view::npos, "JIMAO-UI-SCRIPT-FORBIDDEN");
    domMount(markup.data(), unsigned(markup.size()), hudMarkup.data(), unsigned(hudMarkup.size()));
    activeUI = this;
    objective_.reserve(budget.textBytes);
    radio_.resize(budget.radioLines);
    for (auto& line : radio_)
        line.text.reserve(budget.textBytes);
    core::pmr::String tape{&core::defaultCpuMemoryResource()};
    tape.reserve(20000);
    constexpr const char* directions[] = {"北", "东北", "东", "东南", "南", "西南", "西", "西北"};
    for (int angle = -90; angle <= 450; angle += 5) {
        const int deg = (angle % 360 + 360) % 360, left = (angle + 90) * 4;
        char b[256];
        int count = std::snprintf(b,
            sizeof(b),
            "<i class=\"%s\" style=\"left:%dpx\"></i>",
            deg % 45 == 0       ? "mj"
                : deg % 15 == 0 ? "md"
                                : "mn",
            left);
        tape.append(b, count);
        if (deg % 45 == 0) {
            count = std::snprintf(b,
                sizeof(b),
                "<b class=\"%s\" style=\"left:%dpx\">%s</b>",
                deg % 90 == 0 ? "card" : "ic",
                left,
                directions[deg / 45]);
            tape.append(b, count);
        } else if (deg % 15 == 0) {
            count = std::snprintf(
                b, sizeof(b), "<b class=\"num\" style=\"left:%dpx\">%03d</b>", left, deg);
            tape.append(b, count);
        }
    }
    html(".h-tape", tape);
    core::pmr::String segments{&core::defaultCpuMemoryResource()};
    for (unsigned i = 0; i < 30; ++i)
        segments += "<i></i>";
    html(".h-pips", segments);
    segments.clear();
    for (unsigned i = 0; i < 10; ++i)
        segments += "<i></i>";
    html(".h-hp-bar", segments);
    constexpr std::string_view arc =
        "<svg viewBox=\"-100 -100 200 200\"><path d=\"M -38 -84 A 92 92 0 0 1 38 -84\"/><path class=\"tip\" d=\"M -7 -97 L 0 -106 L 7 -97\"/></svg>";
    for (unsigned i = 0; i < arcs_.size(); ++i) {
        char selector[32];
        std::snprintf(selector, sizeof(selector), "#arc%u", i);
        html(selector, arc);
    }
    const double circumference = 2 * 3.14159265358979323846 * 19;
    style(".h-prompt .fg", "stroke-dasharray", "%.2f", circumference);
    style(".h-prompt .fg", "stroke-dashoffset", "%.2f", circumference);
    std::array<char, 4096> saved{};
    const int length = loadSettings(saved.data(), unsigned(saved.size()));
    require(length >= 0, "JIMAO-UI-SETTINGS-BUDGET");
    if (length) {
        const auto values = Y::parseSingleDocument({saved.data(), std::size_t(length)});
        Y::onlyKeys(values,
            {"type", "contractVersion", "quality", "sensitivity", "volume", "fov", "invert"});
        require(yamlText(Y::required(values, "type")) == "JimaoSettings"
                && Y::uint32(values, "contractVersion") == 1,
            "JIMAO-UI-SETTINGS-CONTRACT");
        settings_.quality = SourceQuality(Y::uint32(values, "quality"));
        settings_.sensitivity = Y::number(values, "sensitivity");
        settings_.volume = Y::number(values, "volume");
        settings_.fieldOfView = Y::number(values, "fov");
        settings_.invert = Y::boolean(values, "invert");
    }
    const int quality = queryQuality();
    require(quality >= 0, "JIMAO-UI-QUERY-QUALITY");
    if (quality)
        settings_.quality = SourceQuality(quality);
    settings();
    markers({});
    reset();
}

SourceBrowserUI::~SourceBrowserUI()
{
    if (activeUI == this)
        activeUI = nullptr;
}

void SourceBrowserUI::settings()
{
    require(unsigned(settings_.quality) <= unsigned(SourceQuality::Ultra)
            && std::isfinite(settings_.sensitivity) && settings_.sensitivity >= .2
            && settings_.sensitivity <= 3 && std::isfinite(settings_.volume)
            && settings_.volume >= 0 && settings_.volume <= 1
            && std::isfinite(settings_.fieldOfView) && settings_.fieldOfView >= 60
            && settings_.fieldOfView <= 95,
        "JIMAO-UI-SETTINGS-RANGE");
    input_.setSensitivity(settings_.sensitivity);
    input_.setInvertY(settings_.invert);
    domValue("#s-sens", settings_.sensitivity);
    domValue("#s-vol", std::floor(settings_.volume * 100 + .5));
    domValue("#s-fov", settings_.fieldOfView);
    formatted("[data-o=sens]", "%.2f×", settings_.sensitivity);
    formatted("[data-o=vol]", "%.0f%%", settings_.volume * 100);
    formatted("[data-o=fov]", "%.0f°", settings_.fieldOfView);
    domAttribute("[data-act=invert]", "aria-pressed", settings_.invert ? "true" : "false");
    text("[data-act=invert] span", settings_.invert ? "开启" : "关闭");
    constexpr const char* names[] = {"auto", "low", "medium", "high", "ultra"};
    for (unsigned i = 1; i < 5; ++i) {
        char selector[64];
        std::snprintf(selector, sizeof(selector), "[data-q=%s]", names[i]);
        domAttribute(selector, "aria-pressed", unsigned(settings_.quality) == i ? "true" : "false");
    }
    text("[data-f=qnote]", "画质设置立即生效；阴影和反射需要片刻重新生成。");
    services_.settingsChanged(settings_);
    char data[256];
    const int count = std::snprintf(data,
        sizeof(data),
        "type: JimaoSettings\ncontractVersion: 1\nquality: %u\nsensitivity: %.17g\nvolume: %.17g\nfov: %.17g\ninvert: %s\n",
        unsigned(settings_.quality),
        settings_.sensitivity,
        settings_.volume,
        settings_.fieldOfView,
        settings_.invert ? "true" : "false");
    require(count > 0 && std::size_t(count) < sizeof(data), "JIMAO-UI-SETTINGS-BUDGET");
    storeSettings(data, unsigned(count));
}

void SourceBrowserUI::panel(std::string_view name)
{
    require(name == "settings" || name == "controls" || name == "about", "JIMAO-UI-PANEL");
    panelOpen_ = true;
    domHidden(".panel", false);
    domToggle(".menu", "panel-open", true);
    for (auto tab : {"settings", "controls", "about"}) {
        char selector[64];
        std::snprintf(selector, sizeof(selector), "[data-tab=%s]", tab);
        domAttribute(selector, "aria-selected", name == tab ? "true" : "false");
        std::snprintf(selector, sizeof(selector), "[data-pane=%s]", tab);
        domHidden(selector, name != tab);
    }
    domFocus(".panel");
}

bool SourceBrowserUI::closePanel()
{
    if (!panelOpen_)
        return false;
    panelOpen_ = false;
    domHidden(".panel", true);
    domToggle(".menu", "panel-open", false);
    return true;
}

void SourceBrowserUI::event(std::string_view kind, std::string_view value, double number)
{
    if (kind == "hover") {
        services_.menuAction(SourceMenuAction::Hover);
        return;
    }
    if (kind == "setting") {
        if (value == "s-sens")
            settings_.sensitivity = number;
        else if (value == "s-vol")
            settings_.volume = number / 100;
        else if (value == "s-fov")
            settings_.fieldOfView = number;
        else
            throw core::DiagnosticError("JIMAO-UI-SETTING-ID");
        settings();
        return;
    }
    require(kind == "click", "JIMAO-UI-EVENT");
    services_.menuAction(SourceMenuAction::Click);
    if (value == "settings" || value == "controls" || value == "about") {
        panel(value);
        return;
    }
    if (value.starts_with("tab:")) {
        panel(value.substr(4));
        return;
    }
    if (value == "close-panel") {
        closePanel();
        return;
    }
    if (value == "invert") {
        settings_.invert = !settings_.invert;
        settings();
        return;
    }
    if (value == "fullscreen") {
        domFullscreen();
        return;
    }
    if (value.starts_with("q:")) {
        constexpr const char* names[] = {"low", "medium", "high", "ultra"};
        for (unsigned i = 0; i < 4; ++i)
            if (value.substr(2) == names[i]) {
                settings_.quality = SourceQuality(i + 1);
                settings();
                return;
            }
        throw core::DiagnosticError("JIMAO-UI-QUALITY");
    }
    if (value == "deploy")
        services_.menuAction(SourceMenuAction::Deploy);
    else if (value == "resume")
        services_.menuAction(SourceMenuAction::Resume);
    else if (value == "restart")
        services_.menuAction(SourceMenuAction::Restart);
    else if (value == "retry")
        services_.menuAction(SourceMenuAction::Retry);
    else if (value == "redeploy")
        services_.menuAction(SourceMenuAction::Redeploy);
    else
        throw core::DiagnosticError("JIMAO-UI-ACTION");
}

void SourceBrowserUI::menu(MissionMenu m)
{
    constexpr const char* names[] = {"none", "title", "paused", "dead", "complete"};
    require(unsigned(m) < std::size(names), "JIMAO-UI-MENU");
    closePanel();
    domAttribute(".menu", "data-screen", names[unsigned(m)]);
    domToggle(".menu", "open", m != MissionMenu::None);
    if (m != MissionMenu::None) {
        char selector[96];
        std::snprintf(
            selector, sizeof(selector), ".m-screen[data-s=%s] .btn.primary", names[unsigned(m)]);
        domFocus(selector);
    } else
        domFocus("#canvas");
}

void SourceBrowserUI::location(bool value)
{
    domToggle(".loc-card", "on", value);
}

void SourceBrowserUI::show(bool value)
{
    visible_ = value;
    domToggle(".hud", "on", value);
}

void SourceBrowserUI::objective(std::string_view value)
{
    require(value.size() <= budget_.textBytes && !core::Utf8Decoder::validate(value),
        "JIMAO-UI-TEXT-BUDGET");
    objective_ = value;
    objectiveTime_ = 0;
    text(".h-obj-t", "");
    domToggle(".h-obj", "has", !value.empty());
    domToggle(".h-obj", "flash", false);
    domToggle(".h-obj", "flash", true);
}

void SourceBrowserUI::relays(unsigned cut, unsigned total)
{
    require(total == 3 && cut <= total, "JIMAO-UI-RELAYS");
    for (unsigned i = 0; i < total; ++i) {
        char selector[64];
        std::snprintf(selector, sizeof(selector), ".h-relays i:nth-of-type(%u)", i + 1);
        domToggle(selector, "cut", i < cut);
    }
    formatted(".h-relays b", "%u/%u", cut, total);
    domToggle(".h-relays", "all", cut >= total && total > 0);
}

void SourceBrowserUI::prompt(std::optional<std::string_view> name, double progress)
{
    require(std::isfinite(progress) && progress >= 0 && progress <= 1, "JIMAO-UI-PROMPT");
    domToggle(".h-prompt", "on", name.has_value());
    if (!name)
        return;
    const auto& state = input_.state();
    const char* key = state.touch ? "交互" : state.gamepad && !state.locked ? "Y" : "E";
    text(".h-key", key);
    domToggle(".h-key", "wide", state.touch);
    char buffer[256];
    const int count = std::snprintf(
        buffer, sizeof(buffer), "按住 %s · %.*s", key, int(name->size()), name->data());
    require(count >= 0 && unsigned(count) < sizeof(buffer), "JIMAO-UI-PROMPT-TEXT");
    text(".h-plabel", {buffer, std::size_t(count)});
    const double rounded = std::floor(progress * 200 + .5) / 200;
    style(".h-prompt .fg",
        "stroke-dashoffset",
        "%.2f",
        2 * 3.14159265358979323846 * 19 * (1 - rounded));
    domToggle(".h-prompt", "busy", rounded > 0);
}

void SourceBrowserUI::markers(std::span<const MissionMarker> values)
{
    require(values.size() <= markers_.size(), "JIMAO-UI-MARKER-BUDGET");
    markerCount_ = unsigned(values.size());
    std::copy(values.begin(), values.end(), markers_.begin());
    for (unsigned i = 0; i < markers_.size(); ++i)
        for (auto prefix : {"wm", "cm"}) {
            char selector[64];
            std::snprintf(selector, sizeof(selector), "#%s%u", prefix, i);
            domHidden(selector, i >= markerCount_);
            if (i < markerCount_) {
                domToggle(selector, "extract", markers_[i].extraction);
                std::snprintf(selector, sizeof(selector), "#%s%u b", prefix, i);
                text(selector, markers_[i].shortName);
            }
        }
}

void SourceBrowserUI::radio(std::string_view value, double seconds)
{
    require(value.size() <= budget_.textBytes && !core::Utf8Decoder::validate(value)
            && std::isfinite(seconds) && seconds > 0,
        "JIMAO-UI-RADIO");
    if (value.empty())
        return;
    require(radioCount_ < radio_.size(), "JIMAO-UI-RADIO-BUDGET");
    auto& line = radio_[(radioHead_ + radioCount_) % radio_.size()];
    line.text = value;
    line.seconds = seconds;
    ++radioCount_;
}

void SourceBrowserUI::clearRadio()
{
    radioCount_ = radioHead_ = 0;
    radioActive_ = false;
    domToggle(".comms", "on", false);
}

void SourceBrowserUI::message(std::string_view value, double seconds)
{
    text(".h-msg", value);
    messageTime_ = value.empty() ? 0 : seconds;
    domToggle(".h-msg", "on", !value.empty());
}

void SourceBrowserUI::warning(std::string_view direction, double seconds)
{
    char buffer[256];
    const int count = std::snprintf(
        buffer, sizeof(buffer), "%.*s有敌人增援", int(direction.size()), direction.data());
    require(count > 0 && unsigned(count) < sizeof(buffer), "JIMAO-UI-WARNING-BUDGET");
    text(".h-warn", {buffer, std::size_t(count)});
    warningTime_ = seconds;
    domRestart(".h-warn");
}

void SourceBrowserUI::reset()
{
    clearRadio();
    for (auto& a : arcs_)
        a.life = 0;
    for (unsigned i = 0; i < feedLife_.size(); ++i) {
        feedLife_[i] = 0;
        char selector[32];
        std::snprintf(selector, sizeof(selector), "#feed%u", i);
        domHidden(selector, true);
    }
    message("", 0);
    prompt({});
    objective("");
    warningTime_ = 0;
    domToggle(".h-warn", "on", false);
}

void SourceBrowserUI::hit(bool kill, bool weak)
{
    domHit(kill ? 2 : weak ? 1 : 0, weak || kill ? 1.5 : 1.15, kill ? 420 : 240);
    if (kill && weak && lastKillFrame_ == frame_) {
        char selector[32];
        std::snprintf(selector, sizeof(selector), "#feed%u", lastFeed_);
        domWeak(selector);
    }
}

void SourceBrowserUI::killed(EnemyKind kind)
{
    const unsigned slot = feedNext_++ % 4;
    lastFeed_ = slot;
    lastKillFrame_ = frame_;
    feedLife_[slot] = 4.2;
    char selector[32];
    std::snprintf(selector, sizeof(selector), "#feed%u", slot);
    html(selector, kind == EnemyKind::Gull ? "<b>机械飞鸥</b> 已摧毁" : "<b>机械猎犬</b> 已摧毁");
    domHidden(selector, false);
    domToggle(selector, "out", false);
    style(selector, "order", "%u", feedNext_);
}

void SourceBrowserUI::damage(core::Vec3 from)
{
    auto* chosen = &arcs_[0];
    for (auto& arc : arcs_) {
        if (arc.life <= 0) {
            chosen = &arc;
            break;
        }
        if (arc.life < chosen->life)
            chosen = &arc;
    }
    chosen->position = from;
    chosen->life = 1.5;
}

void SourceBrowserUI::dead(double time, unsigned cut, unsigned total)
{
    timeText("[data-f=dead-time]", time);
    formatted("[data-f=dead-relays]", "%u/%u", cut, total);
}

void SourceBrowserUI::debrief(const MissionDebrief& d)
{
    timeText("[data-f=time]", d.time);
    if (d.accuracy)
        formatted("[data-f=acc]", "%.0f%%", std::floor(*d.accuracy * 100 + .5));
    else
        text("[data-f=acc]", "—");
    formatted("[data-f=kills]", "%u", d.kills);
    formatted("[data-f=retries]", "%u", d.retries);
    text("[data-f=rating]", d.rating);
}

void SourceBrowserUI::typewrite(
    std::string_view value, double rate, double dt, double& time, std::string_view selector)
{
    time += dt * rate;
    std::size_t offset = 0, units = 0;
    const auto requested = std::size_t(std::floor(time));
    while (offset < value.size() && units < requested) {
        const auto scalar = core::Utf8Cursor::at(value, offset);
        require(scalar.valid, "JIMAO-UI-UTF8");
        units += scalar.value > 0xffff ? 2 : 1;
        offset += scalar.byteLength;
    }
    require(selector.size() < 64, "JIMAO-UI-SELECTOR");
    char target[64]{};
    std::copy(selector.begin(), selector.end(), target);
    text(target, value.substr(0, offset));
}

void SourceBrowserUI::update(double dt,
    const SourcePlayer& player,
    const SourceWeapon& weapon,
    const SourceFrameInput& frame)
{
    require(std::isfinite(dt) && dt >= 0, "JIMAO-UI-DELTA");
    ++frame_;
    if (!radioActive_ && radioCount_) {
        radioActive_ = true;
        radioTime_ = 0;
        radioHold_ = radio_[radioHead_].seconds;
        text(".comms-t", "");
        domToggle(".comms", "on", true);
    }
    if (radioActive_) {
        auto& line = radio_[radioHead_];
        std::size_t units = 0;
        core::Utf8Decoder::visit(line.text, [&](std::uint32_t cp) {
            units += cp > 0xffff ? 2 : 1;
        });
        if (radioTime_ < double(units))
            typewrite(line.text, 58, dt, radioTime_, ".comms-t");
        else {
            radioHold_ -= dt;
            if (radioHold_ <= 0) {
                radioActive_ = false;
                radioHead_ = (radioHead_ + 1) % unsigned(radio_.size());
                --radioCount_;
                if (!radioCount_)
                    domToggle(".comms", "on", false);
            }
        }
    }
    if (!visible_)
        return;
    const auto& p = player.motion();
    const auto& camera = player.camera();
    constexpr double pi = 3.14159265358979323846;
    double heading = std::fmod(-double(p.yaw) * 180 / pi, 360.);
    if (heading < 0)
        heading += 360;
    const double compass = domCompassWidth(), width = domWidth(), height = domHeight();
    style(".h-tape",
        "transform",
        "translate3d(%.1fpx,0,0)",
        std::floor((compass / 2 - (heading + 90) * 4) * 2 + .5) / 2);
    formatted(".h-heading", "%03u", unsigned(std::floor(heading + .5)) % 360);
    domToggle(".h-marks", "off", camera.ads >= .5);
    const auto vp =
        core::multiply(SourceFrameBuilder::sourceProjection(frame.worldFov, float(width / height)),
            core::lookAtRightHanded(frame.eye, frame.focus, frame.up));
    for (unsigned i = 0; i < markerCount_; ++i) {
        const auto& marker = markers_[i];
        const double dx = marker.position.x - p.capsule.feet.x,
                     dz = marker.position.z - p.capsule.feet.z,
                     dist = std::floor(std::hypot(dx, dz) + .5);
        double bearing = std::atan2(dx, -dz) * 180 / pi - heading;
        bearing = std::fmod(bearing + 540, 360.) - 180;
        const double edge = compass / 2 - 14,
                     compassX = std::floor(std::clamp(bearing * 4, -edge, edge) + .5);
        char selector[64];
        std::snprintf(selector, sizeof(selector), "#cm%u", i);
        style(selector, "transform", "translate3d(%.0fpx,0,0)", compassX);
        domToggle(selector, "edge", std::abs(compassX) >= edge);
        std::snprintf(selector, sizeof(selector), "#cm%u span", i);
        formatted(selector, "%.0f米", dist);
        std::snprintf(selector, sizeof(selector), "#wm%u span", i);
        formatted(selector, "%.0f米", dist);
        const auto projected = core::transformPoint(
            vp, marker.position + core::Vec3{0, marker.extraction ? 1.2f : 1.9f, 0});
        double x = projected.x, y = projected.y;
        bool outside = projected.z > 1;
        if (outside) {
            x = -x;
            y = -y;
        }
        if (outside || std::abs(x) > .9 || std::abs(y) > .82) {
            outside = true;
            const double divisor = std::max({std::abs(x) / .9, std::abs(y) / .82, .001});
            x /= divisor;
            y /= divisor;
            if (projected.z > 1) {
                const double d = std::max(std::abs(x) / .9, std::abs(y) / .82);
                if (d < .999 && d > 0) {
                    x /= d;
                    y /= d;
                }
            }
        }
        std::snprintf(selector, sizeof(selector), "#wm%u", i);
        style(selector,
            "transform",
            "translate3d(%.0fpx,%.0fpx,0)",
            std::floor((x * .5 + .5) * width + .5),
            std::floor((-y * .5 + .5) * height + .5));
        domToggle(selector, "offscreen", outside);
        domToggle(selector, "near", dist < 3);
        domToggle(selector, "dim", !outside && std::hypot(x, y * .6) < .16);
    }
    const bool cross = camera.ads <= .6 && player.alive();
    domToggle(".h-cross", "off", !cross);
    if (cross) {
        const double gap =
            std::floor(std::clamp(std::tan(weapon.spread()) / std::tan(frame.worldFov * pi / 360)
                                   * (height / 2)
                               + 4 + (p.sprinting ? 10 : 0),
                           4.,
                           70.)
                    * 2
                + .5)
            / 2;
        style(".c-t", "transform", "translate3d(-50%%,%.1fpx,0) translateY(-100%%)", -gap);
        style(".c-b", "transform", "translate3d(-50%%,%.1fpx,0)", gap);
        style(".c-l", "transform", "translate3d(%.1fpx,-50%%,0) translateX(-100%%)", -gap);
        style(".c-r", "transform", "translate3d(%.1fpx,-50%%,0)", gap);
    }
    formatted(".h-ammo-n", "%02d", weapon.ammo());
    formatted(".h-ammo-r", "%03d", weapon.reserve());
    for (unsigned i = 0; i < 30; ++i) {
        char selector[64];
        std::snprintf(selector, sizeof(selector), ".h-pips i:nth-child(%u)", i + 1);
        domToggle(selector, "off", i >= unsigned(weapon.ammo()));
    }
    const bool low = weapon.ammo() <= 9;
    domToggle(".h-ammo", "low", low);
    const std::string_view cue = weapon.reloading() ? "换弹中"
        : weapon.ammo() == 0
        ? weapon.reserve() > 0 ? input_.state().touch ? "换弹" : "R · 换弹" : "弹药耗尽"
        : low ? "弹药不足"
              : "";
    text(".h-cue", cue);
    domToggle(".h-cue", "on", !cue.empty());
    domToggle(".h-cue", "urgent", weapon.ammo() == 0 && !weapon.reloading());
    const auto health = unsigned(std::max(0., std::ceil(player.health()))),
               segments = unsigned(std::ceil(double(health) / player.maxHealth() * 10));
    formatted(".h-hp-n", "%u", health);
    for (unsigned i = 0; i < 10; ++i) {
        char selector[64];
        std::snprintf(selector, sizeof(selector), ".h-hp-bar i:nth-child(%u)", i + 1);
        domToggle(selector, "off", i >= segments);
    }
    domToggle(".h-health", "crit", segments <= 3);
    domToggle(".h-health", "on", player.health() < player.maxHealth() - .5);
    for (unsigned i = 0; i < arcs_.size(); ++i) {
        auto& a = arcs_[i];
        char selector[32];
        std::snprintf(selector, sizeof(selector), "#arc%u", i);
        if (a.life <= 0) {
            style(selector, "opacity", "0");
            continue;
        }
        a.life -= dt;
        const double bearing = std::atan2(double(a.position.x) - p.capsule.feet.x,
                                   -(double(a.position.z) - p.capsule.feet.z))
            + p.yaw;
        style(selector,
            "transform",
            "translate(-50%%,-50%%) rotate(%.0fdeg)",
            std::floor(bearing * 180 / pi + .5));
        style(selector,
            "opacity",
            "%.2f",
            std::floor(std::clamp(a.life / .6, 0., 1.) * 20 + .5) / 20);
    }
    typewrite(objective_, 46, dt, objectiveTime_, ".h-obj-t");
    if (warningTime_ > 0 && (warningTime_ -= dt) <= 0)
        domToggle(".h-warn", "on", false);
    if (messageTime_ > 0 && (messageTime_ -= dt) <= 0)
        domToggle(".h-msg", "on", false);
    for (unsigned i = 0; i < feedLife_.size(); ++i)
        if (feedLife_[i] > 0) {
            feedLife_[i] -= dt;
            char selector[32];
            std::snprintf(selector, sizeof(selector), "#feed%u", i);
            if (feedLife_[i] <= 0)
                domHidden(selector, true);
            else if (feedLife_[i] < .6)
                domToggle(selector, "out", true);
        }
}

void SourceBrowserUI::boot(std::string_view message, double progress, bool finished)
{
    text("#boot-msg", message);
    style("#boot-fill", "width", "%.1f%%", std::clamp(progress, 0., 1.) * 100);
    domToggle("#boot", "done", finished);
}

void SourceBrowserUI::fatal(std::string_view message)
{
    domFatal(message.data(), unsigned(message.size()));
    domHidden("#fatal", false);
    text("#fatal", message);
}
} // namespace arp::jimao::native
