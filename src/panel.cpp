#include "panel.hpp"

#include <algorithm>
#include <array>

namespace cx7000 {
const std::string_view panel_style = R"CSS(
@media(min-width:850px){
  .cx-sim-active{display:grid;grid-template-columns:1fr 1fr;gap:16px;align-items:start}
  .cx-sim-active>section{min-width:0}
}
.cx-panel{max-width:460px;margin:0 auto;color:#172a2d;font:13px/1.3 system-ui,sans-serif}
.cx-case{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,.6fr) minmax(0,1.56fr);gap:6px;padding:8px;
  background:#a8b8b8;border:1px solid #819393;border-radius:13px;box-shadow:inset 0 0 0 2px #bfcbcb}
.cx-ports,.cx-system,.cx-rail{min-width:0;border-radius:7px;padding:10px 8px}
.cx-ports,.cx-system{background:#e5eeee;border:1px solid #9caeae}
.cx-model{display:block;color:#223c40;font-size:clamp(14px,4vw,19px);font-weight:750}
.cx-port{margin:19px 0 0}
.cx-port b{display:block;font-size:12px;margin-bottom:3px;overflow-wrap:normal}
.cx-usb,.cx-rj45{position:relative;display:block;box-sizing:content-box;border:2px solid #4d6269;border-radius:4px}
/* Aperture dimensions in mm from USB 2.0 and IEC 60603-7, excluding the shell. */
.cx-usb{width:min(calc(100% - 4px),76px);aspect-ratio:12.50 / 5.12;background:#14242b}
.cx-usb-tongue{position:absolute;inset:14% 7% auto;height:22%;background:#94a6a7;border-radius:1px}
.cx-usb-contacts{position:absolute;inset:36% 18% auto;display:flex;justify-content:space-between}
.cx-usb-contacts>i,.cx-rj45-contacts>i{display:block;background:#d6ad5d;border-radius:1px}
.cx-usb-contacts>i{width:10%;height:3px;border-bottom:1px solid #a17c3a}
.cx-ethernet{display:grid;grid-template-columns:11px minmax(0,1fr);column-gap:1px;width:min(100%,68px)}
.cx-rj45{grid-area:1 / 2;width:calc(100% - 4px);aspect-ratio:8.52 / 11.94;background:#829396}
.cx-rj45::before{content:"";position:absolute;inset:0;background:#14242b;
  clip-path:polygon(20% 0,95% 0,100% 4%,100% 96%,95% 100%,20% 100%,20% 77%,0 77%,0 23%,20% 23%)}
.cx-rj45-contacts{position:absolute;inset:9% 6% 9% auto;width:40%;display:flex;flex-direction:column;justify-content:space-between}
.cx-rj45-contacts>i{height:4%;width:100%;border-right:1px solid #a17c3a}
.cx-port-leds,.cx-ethernet .cx-light{display:contents}
.cx-ethernet .cx-dot{grid-area:1 / 1;align-self:start;margin-top:5px}
.cx-ethernet .cx-light + .cx-light .cx-dot{align-self:end;margin:0 0 5px}
.cx-ethernet .cx-light > span:last-child{grid-area:2 / 2;margin-top:5px}
.cx-ethernet .cx-light + .cx-light > span:last-child{grid-row:3;margin-top:3px}
.cx-system{display:flex;flex-direction:column;gap:10px;padding-top:19px}
.cx-sd{margin-top:8px;padding:6px 1px;border-top:3px solid #667d84;color:#223c40;font-size:10px;font-weight:650;text-align:center}
.cx-rail{background:#f4f5ef;border:1px solid #adb9ac;padding:9px 5px}
.cx-rail h3{margin:1px 3px 6px;text-transform:uppercase;letter-spacing:.06em;font-size:10px;color:#3a524e}
.cx-led-grid,.cx-terminal-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:4px 3px}
.cx-led-grid{margin-bottom:14px}
.cx-light{display:flex;align-items:center;gap:4px;color:#253a3e;font-size:10px;font-weight:650;min-width:0}
.cx-led-grid .cx-light{background:#e5eae2;padding:4px 3px;min-height:21px;border-radius:4px}
.cx-dot{display:inline-block;width:9px;height:9px;flex:0 0 9px;border-radius:3px;background:#687c7a;border:1px solid #506764}
[data-color=green] .cx-dot{background:#9bea72;border-color:#3c854b;box-shadow:0 0 4px #7dbd6c}
[data-color=blue] .cx-dot{background:#65c8ff;border-color:#3679a1;box-shadow:0 0 4px #72b9e0}
[data-color=orange] .cx-dot{background:#ffd283;border-color:#9d6b2d;box-shadow:0 0 4px #d99d42}
.cx-terminal-grid{--wire-gap:23px;--socket-size:13px;position:relative;margin-left:var(--wire-gap)}
.cx-wire{position:absolute;grid-row:2 / 8;grid-column:1 / 2;left:calc(-1 * var(--wire-gap));
  width:calc(var(--wire-gap) + 4px + var(--socket-size) / 2);top:14px;bottom:14px;
  border:3px solid #c6652b;border-right:0;border-radius:26px 0 0 26px;z-index:1;pointer-events:none}
.cx-wire::before,.cx-wire::after{content:"";position:absolute;right:-3px;width:6px;height:6px;
  background:#e38d4c;border:1px solid #a95226;border-radius:50%}
.cx-wire::before{top:-4.5px}
.cx-wire::after{bottom:-4.5px}
.cx-pin{display:grid;grid-template-columns:auto minmax(0,1fr);align-items:center;column-gap:4px;min-height:31px;
  padding:3px;background:#e7ece5;border:1px solid #c7d2ca;border-radius:4px;color:#263e3d}
.cx-pin.power{background:#e7ede9;border-color:#afc3b7}
.cx-socket{width:var(--socket-size);height:var(--socket-size);border-radius:50%;border:2px solid #a0b0a7;background:#344949}
.cx-pin-text{white-space:normal;overflow-wrap:anywhere;font-size:10px;font-weight:650;line-height:1.15}
.cx-pin-text b{display:block;color:#526964;font:10px/1.1 ui-monospace,monospace}
.cx-side{display:block;margin:10px 0 0;padding:6px 0 0;border-top:1px solid #acbeb6;color:#3c5656;font-size:10px}
.cx-front-caption{margin:8px 0;color:#3d5754;font-size:12px;text-align:center}
@media(max-width:390px){
  .cx-case{padding:5px;gap:3px;grid-template-columns:minmax(0,.97fr) minmax(0,.55fr) minmax(0,1.76fr)}
  .cx-ports,.cx-system{padding-inline:4px}
  .cx-rail{padding-inline:3px}
  .cx-light,.cx-pin-text{font-size:9px}
  .cx-dot{flex-basis:7px;width:7px;height:7px}
  .cx-terminal-grid{--wire-gap:15px;--socket-size:10px}
  .cx-wire{border-radius:18px 0 0 18px}
}
)CSS";

namespace {
// For each horizontal row on the front, store the left terminal, then the
// right one. The separate LED strip has its own assignments and numbering.
struct Contact {
    unsigned number;
    const char* label;
    bool supply;
};

constexpr std::array<Contact, 16> contacts{{
    {1, "+24 V Us", true}, {9, "0 V Us", true},
    {2, "I1", false}, {10, "I2", false},
    {3, "I3", false}, {11, "I4", false},
    {4, "I5", false}, {12, "I6", false},
    {5, "I7 / AI1", false}, {13, "I8 / AI2", false},
    {6, "+24 V Up", true}, {14, "0 V Up", true},
    {7, "O1", false}, {15, "O2", false},
    {8, "O3 / PWM1", false}, {16, "O4 / PWM2", false},
}};

constexpr std::array<const char*, 12> io_labels{
    "I1", "I2", "I3", "I4", "I5", "I6", "I7", "I8", "O1", "O2", "O3", "O4"
};
constexpr std::array<const char*, 12> channel_ids{
    "onboard.di.1", "onboard.di.2", "onboard.di.3", "onboard.di.4",
    "onboard.di.5", "onboard.di.6", "onboard.di.7", "onboard.di.8",
    "onboard.do.1", "onboard.do.2", "onboard.do.3", "onboard.do.4"
};

std::string light(std::string_view label, std::string_view color, std::string_view signal = {})
{
    const std::string state = color.empty() ? "off" : "on";
    const auto binding = signal.empty() ? std::string{} : " data-signal=\"" + std::string(signal) + "\"";
    return "<span class=cx-light data-led=\"" + std::string(label) + "\" data-state=" + state
        + " data-color=\"" + std::string(color) + "\"" + binding + "><span role=img class=cx-dot aria-label=\""
        + std::string(label) + " LED " + state + "\"></span><span>" + std::string(label) + "</span></span>";
}

bool high(const View& view, std::string_view id)
{
    const auto it = std::find_if(view.channels.begin(), view.channels.end(), [id](const Channel& channel) {
        return channel.id == id;
    });
    return it != view.channels.end() && view.values.at(it - view.channels.begin()) != 0;
}
}

std::string simulator_panel(const View& view)
{
    std::string panel =
        "<figure class=cx-panel aria-label=\"Schematic front view of the CX7000\">"
        "<div class=cx-case><div class=cx-ports><strong class=cx-model>CX7000</strong>"
        "<div class=cx-port><b>X002 · USB</b><span class=cx-usb role=img aria-label=\"USB-A, four contacts under the upper tongue\">"
        "<span class=cx-usb-tongue aria-hidden=true></span>"
        "<span class=cx-usb-contacts aria-hidden=true><i></i><i></i><i></i><i></i></span></span></div>"
        "<div class=cx-port><b>X001 · Ethernet</b><div class=cx-ethernet>"
        "<span class=cx-rj45 role=img aria-label=\"RJ45, latch recess on the left and eight contacts on the right\">"
        "<span class=cx-rj45-contacts aria-hidden=true><i></i><i></i><i></i><i></i><i></i><i></i><i></i><i></i></span></span>"
        "<div class=cx-port-leds>";
    panel += light("Link/Act", view.simulated_link ? "green" : "");
    panel += light("Speed", view.simulated_link ? "orange" : "");
    panel += "</div></div></div></div><div class=cx-system aria-label=\"System diagnostics\">";
    panel += light("TC", view.active ? "green" : "blue");
    panel += light("WD", "");
    panel += light("ERR", "");
    panel += "<span class=cx-sd title=\"Slot under cover\">microSD</span></div>";
    panel += "<div class=cx-rail><h3>LEDs</h3><div class=cx-led-grid>";
    panel += light("Us", "green");
    panel += light("Up", "green");
    panel += light("Link/Act IO", "");
    panel += light("ERR IO", "");
    for (std::size_t i = 0; i < channel_ids.size(); ++i) {
        panel += light(io_labels[i], high(view, channel_ids[i]) ? "green" : "", channel_ids[i]);
    }
    panel += "</div><h3>Terminals</h3><div class=cx-terminal-grid>";
    for (const auto& pin : contacts) {
        const auto number = std::to_string(pin.number);
        panel += "<span class=\"cx-pin" + std::string(pin.supply ? " power" : "") + "\" data-terminal="
            + number + "><span class=cx-socket aria-hidden=true></span><span class=cx-pin-text><b>"
            + number + "</b>" + pin.label + "</span></span>";
    }
    panel += "<span class=cx-wire role=img aria-label=\"Loopback wire connected from O1 at terminal 7 to I1 at terminal 2\"></span>"
             "</div><span class=cx-side>Right-side contacts<br>E-bus / K-bus · +24 V · 0 V</span></div></div>"
             "<figcaption class=cx-front-caption>Digital I/O simulation · O1 → I1</figcaption></figure>";
    return panel;
}
}
