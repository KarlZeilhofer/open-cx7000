#include "cx7000/web.hpp"
#include "cx7000/native_profile.hpp"
#include "cx7000/modbus.hpp"
#include "cx7000/io_program.hpp"
#include "panel.hpp"

#include <utility>
#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <future>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <thread>
#include <sys/socket.h>

namespace cx7000 {
namespace {
namespace net = boost::asio;
namespace http = boost::beast::http;
using tcp = net::ip::tcp;
using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;
using Fields = std::map<std::string, std::string>;

constexpr std::string_view default_sketch = R"CPP(unsigned long lastChange = 0;
bool outputState = false;

void setup() {
    if constexpr (!digital_outputs.empty()) {
        pinMode(digital_outputs[0], OUTPUT);
        digitalWrite(digital_outputs[0], LOW);
    }
    lastChange = millis();
}

void loop() {
    const auto now = millis();
    if (now - lastChange >= 500UL) {
        lastChange = now;
        outputState = !outputState;
        if constexpr (!digital_outputs.empty()) {
            digitalWrite(digital_outputs[0], outputState);
        }
    }
}
)CPP";

constexpr std::string_view style = R"CSS(
:root{color-scheme:light;--ink:#182623;--muted:#4b625e;--a:#176c5e;--line:#ccdcd7;--bg:#edf4f1}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink);font:15px/1.55 system-ui,sans-serif}
main{margin:auto;padding:28px 32px;max-width:1600px}h1,h2{line-height:1.15;margin:0 0 14px}
h1{font-size:clamp(29px,5vw,48px);letter-spacing:-.045em}h2{font-size:20px}p{margin:8px 0 14px}
header{background:#112d27;color:#fff}header main{padding-block:27px}
header p{color:#b8e3d6;margin:0;font-size:14px}section{margin-bottom:20px;padding:22px;background:white;border:1px solid var(--line);border-radius:12px}
a{color:var(--a)}button,.button{padding:7px 13px;background:var(--a);color:white;border:1px solid var(--a);border-radius:5px;
margin:2px 0;line-height:1.5;text-decoration:none;font:inherit;font-weight:600;cursor:pointer}
button.secondary,.secondary{background:white;color:var(--a)}input,select{font:inherit;border:1px solid #819b92;
border-radius:5px;padding:7px 9px;max-width:100%;color:var(--ink);background:white}
form{display:inline-flex;align-items:center;gap:8px;flex-wrap:wrap;max-width:100%}label{font-size:14px}
button,.button{max-width:100%;overflow-wrap:anywhere}
button[aria-pressed=true]{background:#14574c;border-color:#14574c;color:white;box-shadow:inset 0 2px 4px #0d3c35}
button:disabled,input:disabled{color:#63706d;background:#edf1ef;border-color:#c8d2cf;box-shadow:none;cursor:default}
button:disabled[aria-pressed=true]{background:#dce5e1;border-color:#9aa9a5}
table{width:100%;table-layout:fixed;border-collapse:collapse}
th,td{text-align:left;border-bottom:1px solid var(--line);padding:8px 10px;overflow-wrap:anywhere}
th{font-size:13px;color:var(--muted)}input{min-width:0}
.status{font-weight:650;color:var(--a)}
.device-list{display:block;padding:0;margin:14px 0;border:0;width:100%;min-width:0}
.device-list legend{padding:0;margin-bottom:8px;font-size:14px;color:var(--muted)}
form.device-selection-form{display:block;width:100%}
.device-options{display:flex;flex-flow:row nowrap;gap:12px;width:100%;overflow-x:auto;padding:2px 2px 8px}
.device-option{display:flex;align-items:flex-start;gap:10px;flex:0 0 320px;min-width:0;max-width:100%;
border:1px solid var(--line);border-radius:8px;padding:12px;overflow-wrap:anywhere;cursor:pointer}
.device-option:has(input:checked){border-color:var(--a);background:#edf8f3}
.device-option input{flex:none;width:16px;height:16px;padding:0;margin:4px 0 0;accent-color:var(--a)}
.device-option input:focus-visible{outline:2px solid var(--a);outline-offset:3px}
.device-option>span{min-width:0}
.device-list small{display:block;color:var(--muted)}
.program-mode-picker{padding:0;margin:0 0 24px;border:0;min-width:0}
.program-mode-picker legend{padding:0;margin-bottom:10px;font-size:16px;font-weight:650}
.program-mode-options{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}
.program-mode-option{display:flex;align-items:flex-start;gap:10px;min-width:0;padding:16px;border:1px solid var(--line);
border-radius:10px;background:white;cursor:pointer;overflow-wrap:anywhere}
.program-mode-option:has(input:checked){background:#edf8f3;border-color:var(--a)}
.program-mode-option input{flex:none;width:16px;height:16px;margin:4px 0 0;padding:0;accent-color:var(--a)}
.program-mode-option strong{display:block;font-size:16px}.program-mode-option small{display:block;margin-top:5px;color:var(--muted)}
[data-program-mode-panel][hidden]{display:none!important}
.gateway-flow{display:flex;gap:6px 10px;align-items:center;flex-wrap:wrap;font-size:14px;color:var(--muted)}
.runtime-controls{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
.io-program{margin:16px 0;padding:14px 0;border-block:1px solid var(--line)}
.io-program h3{margin:0 0 8px;font-size:16px}.io-program p{margin:7px 0}
.io-program small{color:var(--muted)}.io-program[aria-busy=true] [data-io-program-message]{color:var(--a);font-weight:650}
.program-status{display:flex;align-items:flex-start;gap:10px;margin:10px 0}
.program-status p{margin:0;min-width:0}
.ebus-report{margin:12px 0;padding:12px 14px;border:1px solid var(--line);border-radius:6px;background:#f8fbfa}
.ebus-report pre{margin:8px 0 0;white-space:pre-wrap;overflow-wrap:anywhere;font-size:13px}
.program-spinner{flex:none;width:18px;height:18px;margin-top:3px;border:2px solid var(--line);border-top-color:var(--a);
border-radius:50%;animation:program-spin .8s linear infinite}
.program-spinner[hidden]{display:none}
@keyframes program-spin{to{transform:rotate(360deg)}}
.modbus-access{margin-top:20px;padding-top:18px;border-top:1px solid var(--line)}
.modbus-access h3{margin:0 0 8px;font-size:17px}.modbus-access p{max-width:76ch}
.modbus-connection{display:flex;align-items:baseline;gap:8px 18px;flex-wrap:wrap;color:var(--muted);font-size:14px}
.modbus-access small{display:block;margin-top:8px;color:var(--muted)}
.pdo-heading{margin-bottom:24px}.pdo-heading>a{display:inline-block;margin-bottom:16px}
.pdo-heading h1{font-size:clamp(26px,4vw,38px);margin-bottom:10px}.pdo-heading p{max-width:72ch;color:var(--muted)}
form.pdo-form{display:flex;flex-direction:column;align-items:stretch;gap:22px;width:100%}
.pdo-groups{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,360px),1fr));gap:20px;align-items:start}
.pdo-group{min-width:0;margin:0;padding:8px 0 0;border:1px solid var(--line);border-radius:10px;overflow-wrap:anywhere}
.pdo-group legend{margin-left:14px;padding:0 7px;font-size:15px;font-weight:650}
.pdo-group legend span{margin-left:8px;font-weight:400;color:var(--muted)}
.pdo-option{display:grid;grid-template-columns:18px 72px minmax(0,1fr);gap:10px;align-items:start;
padding:12px 16px;border-top:1px solid var(--line);cursor:pointer}
.pdo-option:has(input:checked){background:#edf8f3}.pdo-option:has(input:disabled){cursor:default}
.pdo-option input{width:16px;height:16px;margin:3px 0 0;padding:0;accent-color:var(--a)}
.pdo-option input:focus-visible{outline:2px solid var(--a);outline-offset:3px}
.pdo-option code{font-size:13px;color:var(--muted);font-variant-numeric:tabular-nums}
.pdo-description{min-width:0}.pdo-description small{display:block;margin-top:3px;color:var(--muted);font-size:12px}
.pdo-timing{display:flex;align-items:center;justify-content:space-between;flex-wrap:wrap;gap:14px;
padding:18px;border:1px solid var(--line);border-radius:10px}
.pdo-timing h2{font-size:17px;margin:0 0 5px}.pdo-timing p{margin:0;color:var(--muted);font-size:14px}
.pdo-timing label{display:flex;flex-direction:column;gap:6px;min-width:min(100%,220px)}
.pdo-actions{display:flex;gap:10px;align-items:center;flex-wrap:wrap;padding-top:18px;border-top:1px solid var(--line)}
@media(prefers-reduced-motion:reduce){.program-spinner{animation:none}}
.sketch-form{display:block;width:100%;margin-top:14px}.sketch-form textarea{display:block;width:100%;min-height:320px;
margin:9px 0;resize:vertical;padding:12px;border:1px solid #819b92;border-radius:5px;background:#f8fbfa;color:var(--ink);
font:13px/1.5 ui-monospace,SFMono-Regular,Consolas,monospace;tab-size:4}.sketch-form textarea:disabled{background:#edf1ef;color:#63706d}
.sketch-controls{margin-top:14px}.sketch-dirty{color:#704317;font-weight:600}.program-sizes{display:block;margin-top:7px}
[data-live-action=activation] button{min-width:120px}
[data-live-action=link] button{min-width:225px}
.simulator-layout{display:grid;grid-template-columns:minmax(0,1fr) 360px;gap:20px;align-items:start}
.channel-scroll{width:100%;overflow-x:auto}.channel-table{min-width:1100px}
.channel-table th,.channel-table td{height:48px;padding:8px;vertical-align:middle}
.channel-name{width:270px}.channel-source{width:245px}.channel-type{width:90px}.channel-value{width:120px}
.channel-address{width:150px}.channel-override{width:110px}.channel-manual{width:200px}
.channel-name form{display:flex;flex-wrap:nowrap;width:100%}.channel-name input{width:100%;min-width:0;flex:1}
.channel-name button{flex:none}.channel-source small,.channel-type small{display:block;color:var(--muted);font-size:12px}
.channel-source code{font-size:11px}.channel-value code{display:block;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;font-variant-numeric:tabular-nums}
.channel-manual form{flex-wrap:nowrap}.channel-manual input{width:100px}.channel-manual button{flex:none}
@media(max-width:1000px){.simulator-layout{grid-template-columns:1fr}}
.notice{color:#704317;background:#fff6e9;border-color:#dcc496}summary{cursor:pointer;font-weight:650}
@media(max-width:650px){main{padding:20px 12px}section{padding:14px}th,td{padding:6px 4px}
button,.button{padding:6px 8px}}
)CSS";

constexpr std::string_view live_script = R"JS(
(() => {
    const lamps = document.querySelectorAll("[data-led]");
    const values = document.querySelectorAll("[data-live-value]");
    const rows = document.querySelectorAll("[data-override-channel]");
    const activation = document.querySelector("[data-live-action=activation]");
    const link = document.querySelector("[data-live-action=link]");
    const status = document.querySelector("[data-runtime-status]");
    const error = document.querySelector("#live-error");
    const runtimeError = document.querySelector("[data-hardware-error]");
    const deviceControls = document.querySelectorAll("[data-device-switch]");
    const program = document.querySelector("[data-io-program]");
    const compile = document.querySelector("[data-live-action=io-compile]");
    const upload = document.querySelector("[data-live-action=io-upload]");
    const sketchCompile = document.querySelector("[data-live-action=sketch-compile]");
    const sketchSource = document.querySelector("[data-sketch-source]");
    const sketchFile = document.querySelector("[data-sketch-file]");
    const sketchControls = document.querySelector("[data-sketch-controls]");
    const sketchStart = document.querySelector("[data-live-action=sketch-start]");
    const sketchStop = document.querySelector("[data-live-action=sketch-stop]");
    const sketchDirtyMessage = document.querySelector("[data-sketch-dirty]");
    const diagnosticsPanel = document.querySelector("[data-program-diagnostics]");
    const modeOptions = document.querySelectorAll("[data-program-mode-option]");
    const modePanels = document.querySelectorAll("[data-program-mode-panel]");
    let programMode = document.querySelector("[data-program-mode-option]:checked")?.value ?? "io";
    for (const radio of deviceControls) {
        radio.addEventListener("change", () => {
            if (radio.checked && !radio.disabled) radio.form?.requestSubmit();
        });
    }
    let compiledSketchSource = document.querySelector("[data-compiled-sketch-source]")?.value ?? null;
    let compiledSketchBuild = program?.dataset.sketchBuild ?? "";
    let active = activation?.getAttribute("action") === "/deactivate";
    let standalone = false;
    let programRunning = false;
    let programBusy = program?.getAttribute("aria-busy") === "true";
    let programState = program ? {
        phase: program.dataset.phase, kind: program.dataset.kind, build_id: program.dataset.build,
        can_compile: program.dataset.canCompile === "true", can_upload: program.dataset.canUpload === "true"
    } : null;
    let programSending = false;
    let programRevision = 0;
    function chooseProgramMode(mode, remember = true) {
        if (mode !== "io" && mode !== "sketch") return;
        programMode = mode;
        for (const option of modeOptions) option.checked = option.value === mode;
        for (const panel of modePanels) panel.hidden = panel.dataset.programModePanel !== mode;
        if (remember) { try { localStorage.setItem("cx7000-program-mode", mode); } catch (_) {} }
        configurationControls();
    }
    for (const option of modeOptions) option.addEventListener("change", () => {
        if (option.checked && !option.disabled) chooseProgramMode(option.value);
    });
    try {
        const savedMode = localStorage.getItem("cx7000-program-mode");
        if (savedMode === "io" || savedMode === "sketch") programMode = savedMode;
    } catch (_) {}
    chooseProgramMode(programMode, false);
    if (!lamps.length && !values.length && !program) return;

    function configurationControls() {
        for (const control of document.querySelectorAll("form[data-configuration-action] button, form[data-configuration-action] input:not([type=hidden]), form[data-configuration-action] textarea:not([hidden])")) {
            control.disabled = programBusy;
        }
        for (const control of deviceControls) control.disabled = active || programBusy;
        for (const option of modeOptions) option.disabled = programBusy;
        if (activation) {
            const button = activation.querySelector("button");
            button.disabled = programBusy;
            button.textContent = active ? "Verbindung beenden" : programMode === "sketch" ? "Monitor starten" : "IO-Gateway aktivieren";
            activation.action = active ? "/deactivate" : "/activate";
            const mode = activation.querySelector("[name=program_mode]");
            if (mode) mode.value = programMode;
        }
        if (compile) compile.querySelector("button").disabled = programBusy || !programState?.can_compile;
        if (sketchCompile) sketchCompile.querySelector("button").disabled = programBusy || !programState?.can_compile;
        const dirty = programState?.kind === "sketch" && (compiledSketchBuild !== programState.build_id
            || compiledSketchSource === null || sketchSource?.value !== compiledSketchSource);
        if (upload) upload.querySelector("button").disabled = programBusy || !programState?.can_upload || dirty || programState?.kind !== programMode;
        if (sketchDirtyMessage) sketchDirtyMessage.hidden = !dirty;
        if (sketchFile) sketchFile.disabled = programBusy;
        const knownSketch = standalone || (programState?.kind === "sketch" && programState.phase === "uploaded");
        if (sketchControls) sketchControls.hidden = !knownSketch;
        if (sketchStart) sketchStart.querySelector("button").disabled = programBusy || !knownSketch || programRunning;
        if (sketchStop) sketchStop.querySelector("button").disabled = programBusy || !knownSketch;
    }

    function showProgram(state) {
        if (!program) return;
        programState = state;
        if (upload) {
            const button = upload.querySelector("button");
            if (state.kind === "sketch") {
                button.setAttribute("form", "sketch-source-form");
                button.setAttribute("formaction", "/io-upload");
            } else {
                button.removeAttribute("form");
                button.removeAttribute("formaction");
            }
        }
        programBusy = programSending || state.phase === "compiling" || state.phase === "uploading";
        const spinner = program.querySelector("[data-program-spinner]");
        if (spinner) spinner.hidden = !programBusy;
        program.dataset.phase = state.phase;
        program.setAttribute("aria-busy", String(programBusy));
        const message = program.querySelector("[data-io-program-message]");
        if (message.textContent !== state.message) message.textContent = state.message;
        const busReport = program.querySelector("[data-ebus-report]");
        const report = state.ebus_report ?? "";
        if (busReport) {
            busReport.hidden = !report;
            const snapshot = busReport.querySelector("pre");
            if (snapshot.textContent !== report) snapshot.textContent = report;
            const caption = busReport.querySelector("strong");
            caption.textContent = state.phase === "error" ? "E-Bus vor der Wiederherstellung" : "E-Bus-Klemmen in Busreihenfolge";
        }
        const counts = state.inputs || state.outputs ? `${state.inputs} Eingänge · ${state.outputs} Ausgänge` : "";
        const count = program.querySelector("[data-io-program-counts]");
        if (count.textContent !== counts) count.textContent = counts;
        const sizes = program.querySelector("[data-program-sizes]");
        if (sizes) {
            const details = state.kind === "sketch" && state.module_bytes
                ? `Sketch · Code ${state.code_bytes} B · Daten ${state.data_bytes} B · BSS ${state.bss_bytes} B · Modul ${state.module_bytes} B` : "I/O-SPS mit Watchdog";
            if (sizes.textContent !== details) sizes.textContent = details;
        }
        configurationControls();
    }

    function light(lamp, color) {
        if (lamp.dataset.color === color) return;
        lamp.dataset.color = color;
        lamp.dataset.state = color ? "on" : "off";
        lamp.firstElementChild.setAttribute("aria-label", lamp.dataset.led + " LED " + lamp.dataset.state);
    }

    function show(state) {
        active = state.active;
        standalone = !!state.standalone;
        programRunning = !!state.program_running;
        if (diagnosticsPanel) diagnosticsPanel.hidden = !state.program_extended || !standalone;
        const statusText = standalone ? (state.active ? "Monitor aktiv" : "Monitor aus")
            + (programRunning ? " · Sketch läuft" : " · Sketch gestoppt") : state.active ? "Active" : "Preview";
        if (status && status.textContent !== statusText) status.textContent = statusText;
        if (runtimeError && runtimeError.textContent !== state.hardware_error) {
            runtimeError.textContent = state.hardware_error;
            runtimeError.hidden = !state.hardware_error;
        }
        for (const control of deviceControls) control.disabled = state.active || programBusy;
        if (activation) {
            const button = activation.querySelector("button");
            const text = state.active ? "Verbindung beenden" : programMode === "sketch" ? "Monitor starten" : "IO-Gateway aktivieren";
            if (button.textContent !== text) {
                activation.action = state.active ? "/deactivate" : "/activate";
                button.textContent = text;
            }
        }
        if (link) {
            const button = link.querySelector("button");
            const text = state.link ? "Disconnect simulated link" : "Reconnect simulated link";
            if (button.textContent !== text) {
                link.action = state.link ? "/pause-link" : "/resume-link";
                button.textContent = text;
            }
            button.disabled = !state.active;
        }
        for (const lamp of lamps) {
            if (lamp.dataset.signal) light(lamp, state.values[lamp.dataset.signal]?.value === "ON" ? "green" : "");
            else if (lamp.dataset.led === "TC") light(lamp, state.active ? "green" : "blue");
            else if (lamp.dataset.led === "Link/Act") light(lamp, state.link ? "green" : "");
            else if (lamp.dataset.led === "Speed") light(lamp, state.link ? "orange" : "");
        }
        for (const cell of values) {
            const value = state.values[cell.dataset.liveValue]?.value ?? "—";
            const code = cell.firstElementChild;
            if (code.textContent !== value) {
                code.textContent = value;
                cell.title = value;
            }
        }
        for (const row of rows) {
            const channel = state.values[row.dataset.overrideChannel];
            if (!channel) continue;
            const toggle = row.querySelector("button[name=enabled]");
            toggle.value = channel.override ? "0" : "1";
            toggle.disabled = standalone || !channel.available;
            toggle.setAttribute("aria-pressed", String(channel.override));
            for (const button of row.querySelectorAll("form[data-live-action=value] button")) {
                button.disabled = standalone || !channel.available || !channel.override;
                if (button.name === "value") {
                    button.setAttribute("aria-pressed", String((channel.manual === "ON") === (button.value === "1")));
                }
            }
            const input = row.querySelector("input[name=value]");
            if (input) {
                input.disabled = standalone || !channel.available || !channel.override;
                if (document.activeElement !== input && input.dataset.preset !== channel.manual) {
                    input.value = channel.manual;
                    input.dataset.preset = channel.manual;
                }
            }
        }
        configurationControls();
    }

    let revision = 0;
    let sending = false;
    async function refresh() {
        const current = ++revision;
        const response = await fetch("/live.json");
        if (!response.ok) throw new Error("Live values unavailable");
        const state = await response.json();
        if (current === revision) show(state);
    }
    async function refreshProgram() {
        if (!program) return;
        const current = ++programRevision;
        const response = await fetch("/io-program.json");
        if (!response.ok) throw new Error("Programmstatus nicht verfügbar");
        const state = await response.json();
        if (current === programRevision) showProgram(state);
    }
    async function refreshDiagnostics() {
        if (!diagnosticsPanel?.open || diagnosticsPanel.hidden || programBusy) return;
        const response = await fetch("/program-diagnostics.json", {headers: {Accept: "application/json"}});
        if (!response.ok) throw new Error(await response.text() || "Programmdiagnose nicht verfügbar");
        const state = await response.json();
        diagnosticsPanel.querySelector("[data-diagnostic-summary]").textContent =
            `Zyklen ${state.cycles} · Laufzeit ${state.last_cycle_us} µs · Maximum ${state.max_cycle_us} µs · Fehler ${state.fault}`;
        const body = diagnosticsPanel.querySelector("[data-program-variables]");
        const focused = document.activeElement;
        if (!body.contains(focused)) {
            body.replaceChildren();
            for (const variable of state.variables) {
                const row = document.createElement("tr");
                for (const value of [variable.name, variable.type, variable.value]) {
                    const cell = document.createElement("td"); cell.textContent = value; row.append(cell);
                }
                const cell = document.createElement("td");
                if (!variable.readonly) {
                    const form = document.createElement("form"); form.method = "post"; form.action = "/program-variable";
                    for (const [name, value] of Object.entries({token: document.querySelector("input[name=token]").value,
                        index: variable.index, scalar: variable.scalar})) {
                        const input = document.createElement("input"); input.type = "hidden"; input.name = name; input.value = value; form.append(input);
                    }
                    const input = document.createElement("input"); input.name = "value"; input.value = variable.edit_value;
                    input.setAttribute("aria-label", variable.name); form.append(input);
                    const button = document.createElement("button"); button.textContent = "Setzen"; form.append(button);
                    form.addEventListener("submit", async event => {
                        event.preventDefault(); button.disabled = true;
                        try {
                            const result = await fetch(form.action, {method: "POST", body: new URLSearchParams(new FormData(form)), headers: {Accept: "application/json"}});
                            if (!result.ok) throw new Error(await result.text());
                            input.blur(); await refreshDiagnostics();
                        } catch (failure) { error.textContent = failure.message; error.hidden = false; }
                        finally { button.disabled = false; }
                    });
                    cell.append(form);
                } else cell.textContent = "Nur lesen";
                row.append(cell); body.append(row);
            }
        }
        diagnosticsPanel.querySelector("[data-program-log]").textContent = state.log.map(entry =>
            `${entry.clock_ms} ms · ${entry.message}${entry.value ? " · " + entry.value : ""}`).join("\n");
    }
    if (diagnosticsPanel) {
        diagnosticsPanel.addEventListener("toggle", () => { refreshDiagnostics().catch(failure => {
            diagnosticsPanel.querySelector("[data-diagnostic-summary]").textContent = failure.message;
        }); });
        const pollDiagnostics = async () => {
            try { await refreshDiagnostics(); } catch (failure) { diagnosticsPanel.querySelector("[data-diagnostic-summary]").textContent = failure.message; }
            setTimeout(pollDiagnostics, 1500);
        };
        pollDiagnostics();
    }
    for (const form of document.querySelectorAll("form[data-live-action]")) {
        form.addEventListener("submit", async event => {
            event.preventDefault();
            if (sending) return;
            sending = true;
            ++revision;
            if (error) error.hidden = true;
            const programAction = event.submitter?.dataset.programAction ?? form.dataset.liveAction;
            const programCommand = programAction === "io-compile" || programAction === "sketch-compile" || programAction === "io-upload";
            try {
                const body = new URLSearchParams(new FormData(form, event.submitter));
                const submittedSketch = sketchSource?.value ?? "";
                if (programAction === "io-upload") {
                    if (programState?.kind === "sketch") body.set("source", submittedSketch);
                    else body.delete("source");
                }
                if (programCommand) {
                    programSending = true;
                    ++programRevision;
                    showProgram({
                        ...programState,
                        kind: programAction === "sketch-compile" ? "sketch" : programAction === "io-compile" ? "io" : programState?.kind,
                        phase: programAction === "io-upload" ? "uploading" : "compiling",
                        message: programAction === "io-upload" ? "Programm wird hochgeladen …" : "Programm wird kompiliert …"
                    });
                }
                const target = event.submitter?.hasAttribute("formaction") ? event.submitter.formAction : form.action;
                const response = await fetch(target, {
                    method: "POST", headers: { Accept: "application/json" },
                    body
                });
                if (!response.ok) throw new Error(await response.text() || "Command rejected");
                if (programAction === "sketch-compile") {
                    compiledSketchSource = submittedSketch;
                    compiledSketchBuild = response.headers.get("X-CX7000-Build") ?? "";
                }
                await refresh();
                await refreshProgram();
            } catch (failure) {
                if (error) {
                    error.textContent = failure.message;
                    error.hidden = false;
                }
            } finally {
                sending = false;
                if (programCommand) programSending = false;
                try { await refreshProgram(); } catch {}
            }
        });
    }
    if (sketchSource) sketchSource.addEventListener("input", configurationControls);
    if (sketchFile) sketchFile.addEventListener("change", async () => {
        const file = sketchFile.files?.[0];
        if (!file) return;
        try {
            const source = await file.text();
            if (new TextEncoder().encode(source).length > 65536 || source.includes("\0")) {
                throw new Error("Sketch-Dateien dürfen höchstens 65536 UTF-8-Bytes enthalten und keine Nullbytes.");
            }
            if (programBusy) throw new Error("Die laufende Programm-Aktion zuerst beenden lassen.");
            sketchSource.value = source;
            configurationControls();
        } catch (failure) {
            if (error) { error.textContent = failure.message; error.hidden = false; }
        }
    });
    async function poll() {
        if (!sending && !document.hidden) {
            try { await refresh(); } catch {}
        }
        setTimeout(poll, 250);
    }
    poll();
    async function pollProgram() {
        if (!document.hidden) {
            try { await refreshProgram(); } catch {}
        }
        setTimeout(pollProgram, 500);
    }
    if (program) pollProgram();
})();
)JS";

std::string escape(std::string_view raw)
{
    std::string result;
    for (char c : raw) {
        switch (c) {
        case '&': result += "&amp;"; break;
        case '<': result += "&lt;"; break;
        case '>': result += "&gt;"; break;
        case '"': result += "&quot;"; break;
        case '\'': result += "&#39;"; break;
        default: result += c;
        }
    }
    return result;
}

std::string decode(std::string_view raw)
{
    std::string decoded;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '+') decoded += ' ';
        else if (c == '%') {
            unsigned value{};
            if (i + 2 >= raw.size()) throw std::invalid_argument("Invalid form encoding");
            const auto* end = raw.data() + i + 3;
            auto parsed = std::from_chars(raw.data() + i + 1, end, value, 16);
            if (parsed.ec != std::errc{} || parsed.ptr != end) {
                throw std::invalid_argument("Invalid form escape");
            }
            if (value == 0) throw std::invalid_argument("Form fields must not contain null bytes");
            decoded += char(value);
            i += 2;
        } else {
            if (c == '\0') throw std::invalid_argument("Form fields must not contain null bytes");
            decoded += c;
        }
    }
    return decoded;
}

Fields fields(std::string_view raw)
{
    Fields result;
    while (!raw.empty()) {
        const auto separator = raw.find('&');
        auto part = raw.substr(0, separator);
        const auto equals = part.find('=');
        if (equals == std::string_view::npos) throw std::invalid_argument("Invalid form");
        if (!result.emplace(decode(part.substr(0, equals)), decode(part.substr(equals + 1))).second) {
            throw std::invalid_argument("Duplicate form field");
        }
        if (separator == std::string_view::npos) break;
        raw.remove_prefix(separator + 1);
    }
    return result;
}

Response response(const Request& request, http::status status, std::string body, const char* content = "text/html;charset=utf-8")
{
    Response result{status, request.version()};
    result.set(http::field::content_type, content);
    result.set(http::field::cache_control, "no-store");
    result.set("X-Content-Type-Options", "nosniff");
    result.set("Content-Security-Policy",
               "default-src 'none'; style-src 'unsafe-inline'; script-src 'self'; connect-src 'self';"
               " form-action 'self'; frame-ancestors 'self'; base-uri 'none'");
    result.body() = std::move(body);
    result.prepare_payload();
    return result;
}

std::string document(std::string_view body)
{
    return "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport "
           "content=\"width=device-width,initial-scale=1\"><title>Open CX7000</title>"
           + std::string("<script defer src=/live.js></script><style>")
           + std::string(style) + std::string(panel_style) + "</style><body>"
           + std::string(body) + "</body></html>";
}

class ModbusListener {
public:
    ModbusListener(net::io_context& context, Gateway& gateway, tcp::endpoint endpoint)
        : context_(context), gateway_(gateway), address_(endpoint.address()),
          acceptor_(context, endpoint), port_(endpoint.port())
    {
        accept();
    }

    unsigned port() const { return port_.load(); }

    void stop()
    {
        stopping_ = true;
        ++generation_;
        boost::system::error_code error;
        acceptor_.close(error);
        for (const auto& session : sessions_) session->socket.close(error);
        sessions_.clear();
    }

    void change_port(unsigned port)
    {
        std::packaged_task<void()> change([this, port] {
            if (stopping_) throw std::runtime_error("The server is stopping; the Modbus port cannot be changed.");
            if (port == port_.load()) return;
            boost::system::error_code error;
            tcp::acceptor next(context_);
            next.open(tcp::v4(), error);
            if (!error) next.set_option(tcp::acceptor::reuse_address(true), error);
            if (!error) next.bind({address_, static_cast<unsigned short>(port)}, error);
            if (!error) next.listen(net::socket_base::max_listen_connections, error);
            if (error) throw std::runtime_error("Cannot use Modbus TCP port " + std::to_string(port) + ". " + error.message());

            ++generation_;
            acceptor_ = std::move(next);
            for (const auto& session : sessions_) {
                session->socket.close(error);
            }
            sessions_.clear();
            port_.store(port);
            accept();
        });
        auto result = change.get_future();
        net::post(context_, [change = std::move(change)]() mutable { change(); });
        result.get();
    }

private:
    struct Session {
        explicit Session(tcp::socket connection) : socket(std::move(connection)) {}
        tcp::socket socket;
        std::array<std::uint8_t, 7> header{};
        std::vector<std::uint8_t> pdu;
    };

    void accept()
    {
        if (stopping_) return;
        acceptor_.async_accept([this, generation = generation_](boost::system::error_code error, tcp::socket socket) {
            if (error || stopping_ || generation != generation_) return;
            if (sessions_.size() < 32) {
                auto session = std::make_shared<Session>(std::move(socket));
                sessions_.insert(session);
                read(session);
            }
            accept();
        });
    }

    void read(const std::shared_ptr<Session>& session)
    {
        net::async_read(session->socket, net::buffer(session->header),
                        [this, session](boost::system::error_code error, std::size_t) {
            auto& header = session->header;
            const unsigned length = unsigned(header[4]) << 8 | header[5];
            if (error || !sessions_.contains(session) || header[2] || header[3] || length < 2 || length > 254) {
                sessions_.erase(session);
                return;
            }
            session->pdu.resize(length - 1);
            net::async_read(session->socket, net::buffer(session->pdu),
                            [this, session](boost::system::error_code read_error, std::size_t) {
                if (read_error || !sessions_.contains(session)) {
                    sessions_.erase(session);
                    return;
                }
                reply(session);
            });
        });
    }

    void reply(const std::shared_ptr<Session>& session)
    {
        auto& header = session->header;
        session->pdu = modbus_response(gateway_, header[6], session->pdu);
        if (session->pdu.empty()) {
            sessions_.erase(session);
            return;
        }
        header[4] = 0;
        header[5] = std::uint8_t(session->pdu.size() + 1);
        const std::array<net::const_buffer, 2> buffers{net::buffer(header), net::buffer(session->pdu)};
        net::async_write(session->socket, buffers, [this, session](boost::system::error_code error, std::size_t) {
            if (error || !sessions_.contains(session)) sessions_.erase(session);
            else read(session);
        });
    }

    net::io_context& context_;
    Gateway& gateway_;
    const net::ip::address address_;
    tcp::acceptor acceptor_;
    std::atomic<unsigned> port_;
    std::size_t generation_{};
    bool stopping_{};
    std::set<std::shared_ptr<Session>> sessions_;
};

class Web {
public:
    Web(Gateway& gateway, ServerSettings settings, ModbusListener& modbus)
        : gateway_(gateway), settings_(std::move(settings)), modbus_(modbus), io_program_(settings_.projects, settings_.esi)
    {
        std::random_device random;
        std::ostringstream token;
        token << std::hex;
        for (int i = 0; i < 8; ++i) token << random() << '-';
        token_ = token.str();
    }

    void request_stop()
    {
        stopping_.store(true);
        io_program_.request_stop();
    }

    Response handle(Request& request)
    {
        if (stopping_.load()) return response(request, http::status::service_unavailable, "The server is stopping.", "text/plain");
        const bool asynchronous = request[http::field::accept] == "application/json";
        try {
            const auto host = request[http::field::host];
            if (settings_.web_address == "127.0.0.1" &&
                host != "127.0.0.1:" + std::to_string(settings_.http_port) &&
                host != "localhost:" + std::to_string(settings_.http_port)) {
                return response(request, http::status::forbidden, "Unexpected HTTP Host", "text/plain");
            }
            if (request.method() == http::verb::get) return get(request);
            if (request.method() != http::verb::post) return response(request, http::status::method_not_allowed, "");
            auto form = fields(request.body());
            if (!form.contains("token") || form.at("token") != token_) {
                return response(request, http::status::forbidden, "Invalid form token", "text/plain");
            }
            const std::string action(request.target());
            const auto build_id = post(action, form);
            if (asynchronous) {
                auto result = response(request, http::status::no_content, "");
                if (!build_id.empty()) result.set("X-CX7000-Build", build_id);
                return result;
            }
            auto redirect = response(request, http::status::see_other, "");
            redirect.set(http::field::location,
                         action == "/override" || action == "/override-value" ? "/#output-overrides" : "/");
            return redirect;
        } catch (const std::exception& error) {
            if (asynchronous) return response(request, http::status::bad_request, error.what(), "text/plain;charset=utf-8");
            return response(request, http::status::bad_request, page(escape(error.what())));
        }
    }

private:
    std::string form(std::string_view action, std::string controls, std::string_view binding = {}) const
    {
        const auto live = binding.empty() ? std::string{} : " data-live-action=\"" + std::string(binding) + "\"";
        const bool configuration = action == "/scan" || action == "/select-device" || action == "/simulate" || action == "/activate"
            || action == "/deactivate" || action == "/rename" || action == "/timeout"
            || action == "/modbus-port" || action == "/io-compile" || action == "/io-upload"
            || action == "/sketch-compile" || action == "/sketch-start" || action == "/sketch-stop"
            || action == "/program-variable" || action == "/program-budget" || action == "/program-clear-log" || action == "/pdo-configuration";
        return "<form method=post action=\"" + std::string(action) + "\""
            + (action == "/sketch-compile" ? " id=sketch-source-form class=sketch-form"
                : action == "/pdo-configuration" ? " class=pdo-form"
                : action == "/select-device" ? " class=device-selection-form" : "") + live
            + (configuration ? " data-configuration-action" : "") + ">"
            + "<input type=hidden name=token value=\"" + token_ + "\">" + controls + "</form>";
    }

    std::string page(std::string_view error = {})
    {
        const auto view = gateway_.view();
        const auto program = io_program_.status(view);
        const bool custom_mode = view.standalone || program.kind == "sketch";
        const std::string custom_hidden = custom_mode ? "" : " hidden";
        const auto mode_panel = [custom_mode](bool custom, std::string body) {
            return "<div data-program-mode-panel=" + std::string(custom ? "sketch" : "io")
                + (custom == custom_mode ? ">" : " hidden>") + body + "</div>";
        };
        std::string source, compiled_source, compiled_build;
        {
            std::scoped_lock lock(mutex_);
            source = sketch_source_;
            compiled_source = compiled_sketch_source_;
            compiled_build = compiled_sketch_build_;
        }
        std::string content = "<header><main><h1>Open CX7000</h1>"
                              "<p>MIT Licensed open source toolchain for the Beckhoff CX7000.</p></main></header><main>";
        if (!error.empty()) content += "<section class=notice>" + std::string(error) + "</section>";
        content += "<p class=notice id=live-error role=status hidden></p>";
        content += "<fieldset class=program-mode-picker><legend>Betriebsart</legend><div class=program-mode-options>"
            "<label class=program-mode-option><input type=radio name=program-mode value=io data-program-mode-option"
            + std::string(custom_mode ? "" : " checked")
            + "><span><strong>Modbus TCP IO-Gateway</strong><small>Externer Steuerrechner · I/O-SPS auf dem CX7000</small></span></label>"
            "<label class=program-mode-option><input type=radio name=program-mode value=sketch data-program-mode-option"
            + std::string(custom_mode ? " checked" : "")
            + "><span><strong>Custom PLC Program</strong><small>Eigenes C++-Programm · läuft eigenständig auf dem CX7000</small></span></label>"
            "</div></fieldset>";
        content += "<section><h2>Devices</h2>"
            + form("/discover", "<button>LAN scannen</button>");
        const std::string disabled = view.active ? " disabled" : "";
        std::string choices = "<fieldset class=device-list><legend>Available devices</legend><div class=device-options>"
            "<label class=device-option><input type=radio name=device value=simulator required data-device-switch"
            + std::string(view.simulated ? " checked" : "") + disabled
            + "><span><strong>CX7000 Simulator</strong><small>Local O1 → I1 loopback</small></span></label>";
        bool no_lan_devices = false;
        {
            std::scoped_lock lock(mutex_);
            no_lan_devices = searched_ && devices_.empty();
            for (const auto& device : devices_) {
                const bool selected = !view.simulated && view.bus.controller.address == device.address
                    && view.bus.controller.net_id == device.net_id;
                choices += "<label class=device-option><input type=radio name=device value=\""
                    + escape(device.address + "|" + device.net_id) + "\" required data-device-switch"
                    + (selected ? " checked" : "") + disabled
                    + "><span><strong>" + escape(device.name.empty() ? "ADS controller" : device.name) + "</strong>"
                    + "<small>IP <code>" + escape(device.address) + "</code> · AMS Net ID <code>"
                    + escape(device.net_id) + "</code></small></span></label>";
            }
        }
        content += form("/select-device", choices + "</div></fieldset>");
        if (no_lan_devices) content += "<p>No LAN devices responded.</p>";
        if (!view.simulated && !view.bus.controller.net_id.empty()) {
            content += "<p>E-bus at <code>" + escape(view.bus.controller.address) + "</code> · ";
            if (view.bus.physical_count) content += std::to_string(*view.bus.physical_count) + " terminals detected.";
            else content += "The master did not report a terminal count. The preview shows the onboard I/O.";
            content += "</p>";
            if (!view.bus.configured.empty()) {
                content += "<ul>";
                for (const auto& terminal : view.bus.configured) {
                    content += "<li>" + std::to_string(terminal.position) + " · " + escape(terminal.model)
                        + " · <a href=\"/pdo-options?position=" + std::to_string(terminal.position) + "\">PDO-Auswahl</a></li>";
                }
                content += "</ul>";
            }
        }
        content += "</section>";
        if (view.simulated) content += "<div class=simulator-layout>";
        if (!view.channels.empty()) {
            content += "<section><h2>Configuration</h2><p class=status data-runtime-status>"
                + (view.standalone ? std::string(view.active ? "Monitor aktiv" : "Monitor aus")
                    + (view.program_running ? " · Sketch läuft" : " · Sketch gestoppt")
                    : std::string(view.active ? "Active" : "Preview")) + "</p>"
                + "<p class=notice role=status data-hardware-error" + std::string(view.hardware_error.empty() ? " hidden>" : ">")
                + escape(view.hardware_error) + "</p>"
                + mode_panel(false, form("/timeout", "<label>Netzwerk-Watchdog (ms) <input type=number name=ms min=100 max=86400000 required value="
                                   + std::to_string(view.timeout.count()) + "></label><button>Set timeout</button>", "timeout"))
                + " <a class=\"button secondary\" href=/config.json download>Export JSON</a>"
                  " <a class=\"button secondary\" href=/cx7000_io.hpp download>Export C++ header</a>"
                  " <a class=\"button secondary\" href=/IO.md download>Export I/O guide</a> ";
            content += "<div class=runtime-controls>" + form(view.active ? "/deactivate" : "/activate",
                            "<input type=hidden name=program_mode value=" + std::string(custom_mode ? "sketch" : "io") + ">"
                                + (view.active ? "<button>Verbindung beenden</button>" : custom_mode ? "<button>Monitor starten</button>" : "<button>IO-Gateway aktivieren</button>"), "activation");
            if (view.simulated) {
                content += mode_panel(false, form(view.simulated_link ? "/pause-link" : "/resume-link",
                                std::string("<button class=secondary") + (view.active ? ">" : " disabled>")
                                    + (view.simulated_link ? "Disconnect simulated link" : "Reconnect simulated link")
                                    + "</button>", "link"));
            }
            content += "</div>";
            std::string modbus = "<article class=modbus-access><h3>I/O-Zugriff über Modbus TCP</h3>"
                "<p class=gateway-flow><strong>Steuerprogramm</strong><span>→ Modbus TCP →</span><strong>Linux-Gateway</strong><span>→ ADS →</span><strong>I/O-SPS auf dem CX7000</strong></p>"
                "<p>Ein Modbus-Client verbindet sich mit diesem Linux-Gateway und kann nach dem Aktivieren die I/O-Werte lesen. "
                "Im I/O-Modus lassen sich auch Ausgänge schreiben. Bei einem eigenen C++-Programm bleibt der Zugriff lesend.</p>"
                "<p class=modbus-connection><span>Adresse: <code>"
                + escape(settings_.modbus_address == "0.0.0.0" ? "IP dieses Linux-Rechners" : settings_.modbus_address)
                + "</code></span><span>Unit-ID: <code>" + std::to_string(modbus_unit) + "</code></span></p>"
                + form("/modbus-port", "<label>TCP-Port <input type=number name=port min=1 max=65535 required value="
                    + std::to_string(modbus_.port()) + "></label><button>Port übernehmen</button>", "modbus-port");
            if (settings_.modbus_address == "127.0.0.1") modbus += "<small>Der Modbus-Zugang ist aktuell nur auf diesem Linux-Rechner erreichbar.</small>";
            modbus += "<small>Die Kanaladressen stehen in der gemeinsamen Kanaltabelle und im I/O-Guide.</small></article>";
            content += mode_panel(false, modbus);
            if (!view.simulated) {
                const bool busy = program.phase == "compiling" || program.phase == "uploading";
                const bool dirty = program.kind == "sketch"
                    && (compiled_build != program.build_id || source != compiled_source);
                const bool known_sketch = view.standalone || (program.kind == "sketch" && program.phase == "uploaded");
                content += "<article class=io-program data-io-program data-phase=\"" + escape(program.phase)
                    + "\" data-kind=\"" + escape(program.kind) + "\" data-build=\"" + escape(program.build_id)
                    + "\" data-can-compile=" + (program.can_compile ? "true" : "false")
                    + " data-can-upload=" + (program.can_upload ? "true" : "false")
                    + " data-sketch-build=\"" + escape(compiled_build) + "\" aria-busy="
                    + (busy ? "true" : "false") + "><h3>Programme für den CX7000</h3>"
                    + "<p>Aus dem bestätigten Scan kompilieren, anschließend auf den CX7000 laden.</p>"
                    + "<div class=runtime-controls>"
                    + mode_panel(false, form("/io-compile", "<button" + std::string(program.can_compile ? ">" : " disabled>")
                        + "I/O-SPS kompilieren</button>", "io-compile"))
                    + form("/io-upload", "<textarea name=source hidden>" + escape(source) + "</textarea>"
                        + "<button class=secondary data-program-action=io-upload"
                        + (program.kind == "sketch" ? " form=sketch-source-form formaction=/io-upload" : "")
                        + std::string(program.can_upload && !dirty && (custom_mode ? program.kind == "sketch" : program.kind == "io") ? ">" : " disabled>")
                        + "Upload</button>", "io-upload") + "</div>"
                    + "<div class=program-status><span class=program-spinner data-program-spinner aria-hidden=true"
                    + std::string(busy ? "></span>" : " hidden></span>")
                    + "<p role=status aria-live=polite data-io-program-message>" + escape(program.message) + "</p></div>"
                    + "<div class=ebus-report data-ebus-report" + std::string(program.ebus_report.empty() ? " hidden>" : ">")
                    + "<strong>" + (program.phase == "error" ? "E-Bus vor der Wiederherstellung" : "E-Bus-Klemmen in Busreihenfolge")
                    + "</strong><pre>" + escape(program.ebus_report) + "</pre></div>"
                    + "<small data-io-program-counts>"
                    + (program.inputs || program.outputs ? std::to_string(program.inputs) + " Eingänge · "
                        + std::to_string(program.outputs) + " Ausgänge" : "") + "</small>"
                    + "<small class=program-sizes data-program-sizes>"
                    + (program.kind == "sketch" && program.module_bytes ? "Sketch · Code " + std::to_string(program.code_bytes)
                        + " B · Daten " + std::to_string(program.data_bytes) + " B · BSS " + std::to_string(program.bss_bytes)
                        + " B · Modul " + std::to_string(program.module_bytes) + " B" : "I/O-SPS mit Watchdog") + "</small>"
                    + mode_panel(false, "<p><small>I/O-SPS kompilieren und hochladen, danach das IO-Gateway aktivieren.</small></p>")
                    + "<div data-program-mode-panel=sketch" + custom_hidden + "><h4>Eigener Arduino-ähnlicher C++-Sketch</h4>"
                    + "<p><small>setup(), loop() und millis() sind verfügbar. digital_inputs und digital_outputs enthalten die Pins des Scans. "
                        "Die Pin-Namen stehen im exportierten C++-Header und I/O-Guide.</small></p>"
                    + "<label>C++-Datei laden <input type=file data-sketch-file accept=\".cpp,.ino,.cc,.cxx,text/plain\""
                        + std::string(busy ? " disabled" : "") + "></label>"
                    + form("/sketch-compile", "<label for=sketch-source>Sketch-Quelltext (maximal 65536 UTF-8-Bytes)</label>"
                        "<textarea id=sketch-source name=source data-sketch-source spellcheck=false maxlength=65536 rows=16"
                        + std::string(busy ? " disabled>" : ">") + escape(source) + "</textarea>"
                        "<button" + std::string(program.can_compile ? ">" : " disabled>")
                        + "Sketch kompilieren</button>", "sketch-compile")
                    + "<textarea hidden data-compiled-sketch-source>" + escape(compiled_source) + "</textarea>"
                    + "<p class=sketch-dirty data-sketch-dirty" + std::string(dirty ? ">" : " hidden>")
                        + "Der Sketch oder sein Build wurde geändert. Vor dem Upload erneut kompilieren.</p>"
                    + "<div class=sketch-controls data-sketch-controls" + std::string(known_sketch ? ">" : " hidden>")
                    + form("/sketch-start", "<button" + std::string(!busy && known_sketch && !view.program_running ? ">" : " disabled>")
                        + "Sketch starten</button>", "sketch-start")
                    + " " + form("/sketch-stop", "<button class=secondary" + std::string(!busy && known_sketch ? ">" : " disabled>")
                        + "Sketch stoppen</button>", "sketch-stop")
                    + "<p><small>Stop pausiert den Sketch und setzt seine Ausgänge auf null. Start setzt ihn mit erhaltenen Variablen fort. Der Monitor zeigt Livewerte; "
                        "ein laufender Sketch läuft beim Beenden des Monitors weiter. Modbus und Overrides sind im Sketch-Modus lesend.</small></p>"
                    + "</div>"
                    + "<details data-program-diagnostics" + std::string(view.program_extended && view.standalone ? ">" : " hidden>")
                    + "<summary>Programmvariablen und Diagnose</summary><p data-diagnostic-summary>Diagnose beim Öffnen laden.</p>"
                    + "<p>Mit CX_EXPORT(variable) freigegebene Werte können hier beobachtet und geändert werden. CX_EXPORT_READONLY(variable) erlaubt nur Lesen.</p>"
                    + "<table><thead><tr><th>Name</th><th>Typ</th><th>Wert</th><th>Ändern</th></tr></thead><tbody data-program-variables></tbody></table>"
                    + form("/program-budget", "<label>Zyklusbudget (ms, 0 = aus) <input name=ms type=number min=0 max=60000 value=0 required></label>"
                        "<button>Budget setzen</button>", "program-budget")
                    + "<p><small>Das Zyklusbudget prüft die Laufzeit nach Rückkehr des Codes. Es ersetzt keinen unabhängigen Watchdog für Endlosschleifen.</small></p>"
                    + "<pre data-program-log aria-label=\"Programmmeldungen\"></pre>"
                    + form("/program-clear-log", "<button class=secondary>Meldungen löschen</button>", "program-clear-log")
                    + "</details></div></article>";
            }
            content += "</section>";
        }
        if (view.simulated) {
            content += "<section><h2>CX7000 front panel</h2>" + simulator_panel(view) + "</section></div>";
        }
        if (!view.channels.empty()) {
            content += "<section id=output-overrides><h2>Kanäle</h2>"
                + mode_panel(false, "<p>Kanalnamen, Istwerte und Ausgangs-Overrides stehen gemeinsam in einer Zeile. Ein Override übersteuert den externen Sollwert.</p>")
                + mode_panel(true, "<p>Kanalnamen und Istwerte des eigenen Programms. Die Ausgänge werden vom C++-Programm gesteuert.</p>")
                + channel_table(view, custom_mode) + "</section>";
        }
        return document(content + "</main>");
    }

    std::string channel_table(const View& view, bool custom_mode)
    {
        const std::string gateway_column = custom_mode ? " data-program-mode-panel=io hidden" : " data-program-mode-panel=io";
        std::string content = "<div class=channel-scroll><table class=channel-table><thead><tr>"
            "<th class=channel-name>Name</th><th class=channel-source>Kanal</th><th class=channel-type>Typ</th>"
            "<th class=channel-value>Istwert</th><th class=channel-address" + gateway_column + ">Modbus-Adresse</th>"
            "<th class=channel-override" + gateway_column + ">Override</th><th class=channel-manual" + gateway_column + ">Sollwert</th></tr></thead><tbody>";
        for (std::size_t i = 0; i < view.channels.size(); ++i) {
            const auto& channel = view.channels[i];
            const auto id = "<input type=hidden name=id value=\"" + escape(channel.id) + "\">";
            const auto actual = channel_available(view, channel) ? escape(format_value(channel.type, view.values[i])) : view.active ? "Unmapped" : "—";
            content += "<tr" + (channel.output ? " data-override-channel=\"" + escape(channel.id) + "\"" : "") + "><td class=channel-name>"
                + form("/rename", id + "<input name=name aria-label=\"Kanalname " + escape(channel.id) + "\" maxlength=512 required value=\""
                    + escape(channel.name) + "\"><button class=secondary>Save</button>", "rename")
                + "</td><td class=channel-source><strong>" + escape(channel.terminal) + "</strong><small>"
                + (channel.station ? "Position " + std::to_string(channel.station) : "Onboard") + " · <code>" + escape(channel.id) + "</code></small></td>"
                "<td class=channel-type><code>" + std::string(type_name(channel.type)) + "</code><small>" + (channel.output ? "Ausgang" : "Eingang") + "</small></td>"
                "<td class=channel-value data-live-value=\"" + escape(channel.id) + "\" title=\"" + actual + "\"><code>" + actual + "</code></td>"
                "<td class=channel-address" + gateway_column + "><code>" + std::string(area_name(channel.area)) + " " + std::to_string(channel.address) + "</code></td>";
            if (!channel.output) {
                content += "<td class=channel-override" + gateway_column + ">—</td><td class=channel-manual" + gateway_column + ">—</td></tr>";
                continue;
            }
            const bool enabled = view.overridden[i];
            const bool available = channel_available(view, channel) && !view.standalone;
            const auto manual = view.manual_values[i].value_or(view.values[i]);
            const std::string disabled = available && enabled ? "" : " disabled";
            content += "<td class=channel-override" + gateway_column + ">"
                + form("/override", id + "<button class=secondary type=submit name=enabled value="
                    + (enabled ? "0 aria-pressed=true" : "1 aria-pressed=false") + (available ? "" : " disabled") + ">Override</button>", "override")
                + "</td><td class=channel-manual" + gateway_column + ">";
            if (channel.type == Type::boolean) {
                content += form("/override-value", id + "<button class=secondary type=submit name=value value=0 aria-pressed="
                    + (manual ? "false" : "true") + disabled + ">OFF</button><button class=secondary type=submit name=value value=1 aria-pressed="
                    + (manual ? "true" : "false") + disabled + ">ON</button>", "value");
            } else {
                const auto preset = escape(format_value(channel.type, manual));
                content += form("/override-value", id + "<input name=value inputmode=decimal aria-label=\"Override value\" required value=\""
                    + preset + "\" data-preset=\"" + preset + "\"" + disabled + "><button" + disabled + ">Set</button>", "value");
            }
            content += "</td></tr>";
        }
        return content + "</tbody></table></div>";
    }

    Response get(const Request& request)
    {
        if (request.target() == "/") return response(request, http::status::ok, page());
        const std::string target(request.target());
        if (target.starts_with("/pdo-options?")) {
            std::unique_lock configuration(configuration_mutex_, std::try_to_lock);
            if (!configuration.owns_lock()) throw std::runtime_error("Eine Konfigurationsaktion läuft.");
            const auto query = fields(std::string_view(target).substr(target.find('?') + 1));
            unsigned position{};
            const auto& value = query.at("position");
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), position);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) throw std::invalid_argument("Invalid terminal position");
            const auto view = gateway_.view();
            const auto terminal = std::find_if(view.bus.configured.begin(), view.bus.configured.end(), [&](const auto& item) { return item.position == position; });
            if (view.simulated || terminal == view.bus.configured.end()) throw std::invalid_argument("Select a scanned hardware terminal");
            NativeProfileOptions options;
            options.description_only = true;
            const auto profile = load_native_profile(settings_.esi, terminal->identity, options);
            bool configurable_pdos = false;
            if (profile.mailbox) {
                const auto capability = profile.mailbox->coe_options.find("PdoAssign");
                configurable_pdos = capability != profile.mailbox->coe_options.end()
                    && (capability->second == "1" || capability->second == "true");
            }
            std::string heading = "<div class=pdo-heading><a href=/>← Geräteübersicht</a><h1>" + escape(profile.model)
                + " · PDO-Auswahl</h1><p>Klemme " + std::to_string(position)
                + " · Änderungen werden beim nächsten Kompilieren übernommen.</p>";
            if (!configurable_pdos) heading += "<p>Die PDO-Zuordnung dieser Klemme ist fest vorgegeben.</p>";
            if (view.active) heading += "<p>Zum Ändern zuerst die aktive Verbindung beenden.</p>";
            heading += "</div>";
            std::string controls = "<input type=hidden name=position value=" + std::to_string(position) + "><div class=pdo-groups>";
            for (const auto& manager : profile.sync_managers) {
                if (manager.usage != "Inputs" && manager.usage != "Outputs") continue;
                const unsigned sm = manager.number;
                controls += "<fieldset class=pdo-group><legend>" + std::string(manager.usage == "Outputs" ? "Ausgänge" : "Eingänge")
                    + "<span>SyncManager " + std::to_string(sm) + "</span></legend><input type=hidden name=sm_" + std::to_string(sm) + " value=1>";
                for (const auto& pdo : profile.available_pdos) {
                    if (pdo.output != (manager.usage == "Outputs")) continue;
                    const auto selected = terminal->pdo_assignment.find(sm);
                    const bool checked = selected == terminal->pdo_assignment.end() ? pdo.manager == sm : std::find(selected->second.begin(), selected->second.end(), pdo.index) != selected->second.end();
                    const auto name = "pdo_" + std::to_string(sm) + "_" + std::to_string(pdo.index);
                    const bool writable = configurable_pdos && !pdo.mandatory && !view.active;
                    std::ostringstream index; index << "0x" << std::hex << pdo.index;
                    controls += "<label class=pdo-option><input type=checkbox name=\"" + name + "\" value=1"
                        + (checked ? " checked" : "") + (writable ? "" : " disabled") + "><code>" + index.str()
                        + "</code><span class=pdo-description>" + escape(pdo.name.empty() ? "Prozessdaten" : pdo.name);
                    if (pdo.mandatory) controls += "<small>Erforderlich</small>";
                    else if (!configurable_pdos && checked) controls += "<small>Fest zugeordnet</small>";
                    controls += "</span></label>";
                    if (!writable && checked) controls += "<input type=hidden name=\"" + name + "\" value=1>";
                }
                controls += "</fieldset>";
            }
            controls += "</div><div class=pdo-timing><div><h2>Taktung</h2><p>Synchronisation des Datenaustauschs</p></div>";
            if (profile.dc_modes.empty()) controls += "<span>Free Run</span><input type=hidden name=dc value=\"\">";
            else {
                controls += "<label for=pdo-dc>Taktmodus<select id=pdo-dc name=dc" + std::string(view.active ? " disabled>" : ">") + "<option value=\"\">Free Run</option>";
                for (const auto& mode : profile.dc_modes) controls += "<option value=\"" + escape(mode.name) + "\"" + (mode.name == terminal->dc_mode ? " selected" : "") + ">" + escape(mode.name) + "</option>";
                controls += "</select></label>";
            }
            controls += "</div><div class=pdo-actions><button" + std::string(view.active ? " disabled>" : ">")
                + "Auswahl übernehmen</button><a class=\"button secondary\" href=/>Abbrechen</a></div>";
            return response(request, http::status::ok, "<!doctype html><html lang=de><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\"><title>PDO-Auswahl</title><style>"
                + std::string(style) + "</style><body><main><section>" + heading + form("/pdo-configuration", controls) + "</section></main></body></html>");
        }
        if (request.target() == "/live.js") {
            return response(request, http::status::ok, std::string(live_script), "text/javascript;charset=utf-8");
        }
        if (request.target() == "/live.json") {
            return response(request, http::status::ok, live_json(gateway_.view()), "application/json");
        }
        if (request.target() == "/program-diagnostics.json") {
            std::unique_lock configuration(configuration_mutex_, std::try_to_lock);
            if (!configuration.owns_lock()) return response(request, http::status::service_unavailable, "Eine Konfigurationsaktion läuft.", "text/plain;charset=utf-8");
            const auto state = gateway_.program_diagnostics();
            rapidjson::StringBuffer buffer;
            rapidjson::Writer<rapidjson::StringBuffer> json(buffer);
            const auto string = [&](const char* key, std::string_view value) {
                json.Key(key); json.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
            };
            json.StartObject();
            json.Key("running"); json.Bool(state.state.running);
            json.Key("fault"); json.Uint(state.state.fault);
            json.Key("cycles"); json.Uint(state.cycles);
            json.Key("last_cycle_us"); json.Uint(state.state.last_cycle_us);
            json.Key("max_cycle_us"); json.Uint(state.state.max_cycle_us);
            json.Key("budget_ms"); json.Uint(state.budget_ms);
            json.Key("overruns"); json.Uint(state.overruns);
            json.Key("features"); json.Uint(state.features);
            json.Key("hard_watchdog_ms"); json.Uint(state.hard_watchdog_ms);
            json.Key("native_service_error"); json.Uint(state.native_service_error);
            json.Key("native_watchdog_active"); json.Bool(state.native_watchdog_active != 0);
            json.Key("setup_count"); json.Uint(state.setup_count);
            json.Key("log_overwrites"); json.Uint(state.log_overwrites);
            json.Key("variables"); json.StartArray();
            for (const auto& variable : state.variables) {
                json.StartObject();
                json.Key("index"); json.Uint(variable.index);
                string("name", variable.name);
                json.Key("scalar"); json.Uint(unsigned(variable.scalar));
                string("type", type_name(Type(variable.scalar)));
                json.Key("readonly"); json.Bool(variable.readonly);
                const auto value = format_value(Type(variable.scalar), variable.value);
                string("value", value);
                string("edit_value", variable.scalar == ProcessImageScalar::boolean ? (variable.value ? "1" : "0") : value);
                json.EndObject();
            }
            json.EndArray();
            json.Key("log"); json.StartArray();
            for (const auto& entry : state.log) {
                json.StartObject();
                json.Key("sequence"); json.Uint(entry.sequence);
                json.Key("clock_ms"); json.Uint(entry.clock_ms);
                string("message", entry.message);
                string("value", entry.flags & 1U && entry.scalar <= unsigned(ProcessImageScalar::f64)
                    ? format_value(Type(entry.scalar), entry.value) : "");
                json.EndObject();
            }
            json.EndArray(); json.EndObject();
            return response(request, http::status::ok, buffer.GetString(), "application/json");
        }
        if (request.target() == "/io-program.json") {
            const auto state = io_program_.status(gateway_.view());
            rapidjson::StringBuffer buffer;
            rapidjson::Writer<rapidjson::StringBuffer> json(buffer);
            const auto field = [&](const char* key, const std::string& value) {
                json.Key(key);
                json.String(value.data(), static_cast<rapidjson::SizeType>(value.size()));
            };
            json.StartObject();
            field("phase", state.phase);
            field("message", state.message);
            field("build_id", state.build_id);
            field("kind", state.kind);
            field("ebus_report", state.ebus_report);
            json.Key("inputs"); json.Uint(state.inputs);
            json.Key("outputs"); json.Uint(state.outputs);
            json.Key("can_compile"); json.Bool(state.can_compile);
            json.Key("can_upload"); json.Bool(state.can_upload);
            json.Key("code_bytes"); json.Uint(state.code_bytes);
            json.Key("data_bytes"); json.Uint(state.data_bytes);
            json.Key("bss_bytes"); json.Uint(state.bss_bytes);
            json.Key("module_bytes"); json.Uint(state.module_bytes);
            json.EndObject();
            return response(request, http::status::ok, buffer.GetString(), "application/json");
        }
        if (request.target() == "/values") {
            const auto view = gateway_.view();
            return response(request, http::status::ok, document(channel_table(view, view.standalone)));
        }
        if (request.target() == "/front") {
            const auto view = gateway_.view();
            if (!view.simulated) return response(request, http::status::not_found, "Not found", "text/plain");
            return response(request, http::status::ok, document(simulator_panel(view)));
        }
        if (request.target() == "/cx7000_io.hpp") {
            auto result = response(request, http::status::ok, export_cpp(gateway_.view()), "text/plain;charset=utf-8");
            result.set(http::field::content_disposition, "attachment; filename=cx7000_io.hpp");
            return result;
        }
        if (request.target() == "/IO.md") {
            auto result = response(request, http::status::ok,
                                   export_markdown(gateway_.view(), settings_.modbus_address, modbus_.port()),
                                   "text/markdown;charset=utf-8");
            result.set(http::field::content_disposition, "attachment; filename=IO.md");
            return result;
        }
        if (request.target() == "/config.json") {
            auto result = response(request, http::status::ok,
                                   export_json(gateway_.view(), settings_.modbus_address, modbus_.port()),
                                   "application/json");
            result.set(http::field::content_disposition, "attachment; filename=cx7000-config.json");
            return result;
        }
        return response(request, http::status::not_found, "Not found", "text/plain");
    }

    std::string post(const std::string& route, const Fields& form)
    {
        if (stopping_.load()) throw std::runtime_error("The server is stopping.");
        std::unique_lock configuration(configuration_mutex_, std::defer_lock);
        if (route == "/scan" || route == "/select-device" || route == "/simulate" || route == "/activate" || route == "/deactivate"
            || route == "/rename" || route == "/timeout" || route == "/modbus-port"
            || route == "/io-compile" || route == "/io-upload" || route == "/sketch-compile"
            || route == "/sketch-start" || route == "/sketch-stop" || route == "/program-variable"
            || route == "/program-budget" || route == "/program-clear-log" || route == "/pdo-configuration") {
            if (!configuration.try_lock()) throw std::runtime_error("A configuration operation is already running. Wait for it to finish.");
        }
        if (route == "/discover") {
            auto devices = discover({});
            std::scoped_lock lock(mutex_);
            devices_ = std::move(devices);
            searched_ = true;
        } else if (route == "/simulate") {
            gateway_.select_simulator();
        } else if (route == "/scan" || route == "/select-device") {
            if (gateway_.view().active) throw std::runtime_error("Deactivate the current configuration before selecting another device");
            if (route == "/select-device" && form.at("device") == "simulator") {
                gateway_.select_simulator();
                return {};
            }
            Device choice;
            {
                std::scoped_lock lock(mutex_);
                for (const auto& device : devices_) {
                    const bool selected = route == "/select-device"
                        ? form.at("device") == device.address + "|" + device.net_id
                        : device.address == form.at("address") && device.net_id == form.at("net");
                    if (selected) choice = device;
                }
            }
            if (choice.address.empty()) throw std::invalid_argument("Select a discovered controller");
            auto local = settings_.local_net_id.empty() ? local_ipv4(choice.address) + ".1.1" : settings_.local_net_id;
            auto bus = inspect_bus(choice, local);
            auto channels = catalog_channels(bus, settings_.esi);
            gateway_.preview(std::move(bus), std::move(channels));
        } else if (route == "/pdo-configuration") {
            auto view = gateway_.view();
            if (view.active || view.simulated) throw std::runtime_error("Deactivate the hardware configuration before changing PDOs");
            const auto parse = [](std::string_view text) {
                unsigned value{};
                const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
                if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size()) throw std::invalid_argument("Invalid PDO selection");
                return value;
            };
            const auto position = parse(form.at("position"));
            auto terminal = std::find_if(view.bus.configured.begin(), view.bus.configured.end(), [&](const auto& item) { return item.position == position; });
            if (terminal == view.bus.configured.end()) throw std::invalid_argument("Invalid terminal position");
            terminal->pdo_assignment.clear();
            terminal->dc_mode = form.at("dc");
            for (const auto& [key, value] : form) {
                if (key.starts_with("sm_")) terminal->pdo_assignment.try_emplace(parse(std::string_view(key).substr(3)));
                if (key.starts_with("pdo_")) {
                    const auto separator = key.find('_', 4);
                    if (separator == std::string::npos || value != "1") throw std::invalid_argument("Invalid PDO selection");
                    terminal->pdo_assignment[parse(std::string_view(key).substr(4, separator - 4))].push_back(parse(std::string_view(key).substr(separator + 1)));
                }
            }
            auto channels = catalog_channels(view.bus, settings_.esi);
            for (auto& channel : channels) {
                const auto old = std::find_if(view.channels.begin(), view.channels.end(), [&](const auto& item) { return item.id == channel.id && item.type == channel.type; });
                if (old != view.channels.end()) channel.name = old->name;
            }
            gateway_.preview(std::move(view.bus), std::move(channels));
            io_program_.invalidate();
        } else if (route == "/rename") {
            gateway_.rename(form.at("id"), form.at("name"));
        } else if (route == "/modbus-port") {
            const auto previous = modbus_.port();
            modbus_.change_port(parse_tcp_port(form.at("port")));
            if (modbus_.port() != previous) io_program_.invalidate();
        } else if (route == "/timeout") {
            const auto& text = form.at("ms");
            std::int64_t ms{};
            const auto* end = text.data() + text.size();
            auto result = std::from_chars(text.data(), end, ms);
            if (result.ec != std::errc{} || result.ptr != end) throw std::invalid_argument("Invalid watchdog time");
            gateway_.timeout(std::chrono::milliseconds(ms));
        } else if (route == "/io-compile") io_program_.compile(gateway_.view(), settings_.modbus_address, modbus_.port());
        else if (route == "/sketch-compile") {
            const auto found = form.find("source");
            if (found == form.end() || found->second.size() > 65536 || found->second.find('\0') != std::string::npos) {
                throw std::invalid_argument("Sketch source must contain 1–65536 UTF-8 bytes without null bytes");
            }
            const auto& source = found->second;
            {
                std::scoped_lock lock(mutex_);
                sketch_source_ = source;
            }
            if (source.empty()) throw std::invalid_argument("Sketch source must contain 1–65536 UTF-8 bytes without null bytes");
            io_program_.compile_sketch(gateway_.view(), source, settings_.modbus_address, modbus_.port());
            const auto build_id = io_program_.status(gateway_.view()).build_id;
            {
                std::scoped_lock lock(mutex_);
                compiled_sketch_source_ = source;
                compiled_sketch_build_ = build_id;
            }
            return build_id;
        }
        else if (route == "/io-upload") {
            if (io_program_.status(gateway_.view()).kind == "sketch") {
                const auto source = form.find("source");
                if (source == form.end()) throw std::invalid_argument("Den aktuellen Sketch-Quelltext für den Upload mitsenden.");
                io_program_.upload(gateway_, source->second);
            } else io_program_.upload(gateway_);
        }
        else if (route == "/sketch-start") gateway_.set_program_running(true);
        else if (route == "/sketch-stop") gateway_.set_program_running(false);
        else if (route == "/program-variable") {
            const auto parse = [&](const char* key) {
                unsigned result;
                const auto& value = form.at(key);
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) throw std::invalid_argument("Invalid variable index or type");
                return result;
            };
            gateway_.set_program_variable(parse("index"), parse("scalar"), form.at("value"));
        }
        else if (route == "/program-budget") {
            std::uint32_t result;
            const auto& value = form.at("ms");
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) throw std::invalid_argument("Invalid cycle budget");
            gateway_.set_program_budget(std::chrono::milliseconds(result));
        }
        else if (route == "/program-clear-log") gateway_.clear_program_log();
        else if (route == "/activate") {
            const auto mode = form.find("program_mode");
            if (mode == form.end()) gateway_.activate();
            else if (mode->second == "io") gateway_.activate(ProgramKind::io);
            else if (mode->second == "sketch") gateway_.activate(ProgramKind::sketch);
            else throw std::invalid_argument("Invalid program mode");
        }
        else if (route == "/deactivate") gateway_.deactivate();
        else if (route == "/pause-link") gateway_.set_simulated_link(false);
        else if (route == "/resume-link") gateway_.set_simulated_link(true);
        else if (route == "/override") {
            const auto& enabled = form.at("enabled");
            if (enabled != "0" && enabled != "1") throw std::invalid_argument("Invalid override state");
            gateway_.set_override_enabled(form.at("id"), enabled == "1");
        } else if (route == "/override-value") gateway_.set_override_value(form.at("id"), form.at("value"));
        else throw std::invalid_argument("Unknown action");
        return {};
    }

    Gateway& gateway_;
    ServerSettings settings_;
    ModbusListener& modbus_;
    IoProgram io_program_;
    std::mutex configuration_mutex_;
    std::mutex mutex_;
    std::vector<Device> devices_;
    bool searched_{};
    std::string sketch_source_{default_sketch};
    std::string compiled_sketch_source_, compiled_sketch_build_;
    std::atomic<bool> stopping_{};
    std::string token_;
};

class HttpSessions {
public:
    ~HttpSessions()
    {
        stop();
        join();
    }

    template<class Handle> void start(tcp::socket socket, const Handle& handle)
    {
        reap();
        auto session = std::make_shared<Session>(std::move(socket));
        {
            std::scoped_lock lock(mutex_);
            if (stopping_ || sessions_.size() >= 32) return;
            sessions_.insert(session);
        }
        try {
            // Allocate the bookkeeping before creating a joinable thread.
            workers_.push_back({session, {}});
            try {
                workers_.back().thread = std::thread([this, session, handle] {
                    try { handle(session->socket); } catch (...) {}
                    {
                        std::scoped_lock lock(mutex_);
                        boost::system::error_code error;
                        session->socket.close(error);
                        sessions_.erase(session);
                    }
                    session->finished.store(true);
                });
            } catch (...) {
                workers_.pop_back();
                throw;
            }
        } catch (...) {
            std::scoped_lock lock(mutex_);
            sessions_.erase(session);
            throw;
        }
    }

    void stop()
    {
        std::scoped_lock lock(mutex_);
        stopping_ = true;
        // Never close a socket from this thread. Workers close under the same
        // lock, so the native descriptor cannot be reused during shutdown.
        for (const auto& session : sessions_) ::shutdown(session->socket.native_handle(), SHUT_RDWR);
    }

    bool empty()
    {
        std::scoped_lock lock(mutex_);
        return sessions_.empty();
    }

    bool stopping()
    {
        std::scoped_lock lock(mutex_);
        return stopping_;
    }

    void join()
    {
        for (auto& worker : workers_) if (worker.thread.joinable()) worker.thread.join();
        workers_.clear();
    }

private:
    struct Session {
        explicit Session(tcp::socket connection) : socket(std::move(connection)) {}
        tcp::socket socket;
        std::atomic<bool> finished{};
    };
    struct Worker {
        std::shared_ptr<Session> session;
        std::thread thread;
    };

    void reap()
    {
        for (auto worker = workers_.begin(); worker != workers_.end();) {
            if (!worker->session->finished.load()) { ++worker; continue; }
            worker->thread.join();
            worker = workers_.erase(worker);
        }
    }

    std::mutex mutex_;
    std::set<std::shared_ptr<Session>> sessions_;
    std::vector<Worker> workers_;
    bool stopping_{};
};

template<class Handle> void accept_clients(tcp::acceptor& acceptor, const Handle& handle, HttpSessions& sessions)
{
    acceptor.async_accept([&](boost::system::error_code error, tcp::socket socket) {
        if (error || sessions.stopping()) return;
        try { sessions.start(std::move(socket), handle); }
        catch (const std::exception& failure) { std::cerr << "Cannot start HTTP session: " << failure.what() << '\n'; }
        accept_clients(acceptor, handle, sessions);
    });
}
}

unsigned parse_tcp_port(std::string_view text)
{
    unsigned port{};
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, port);
    if (result.ptr != end || result.ec != std::errc{} || !port || port > 65535) {
        throw std::invalid_argument("Invalid TCP port");
    }
    return port;
}

std::string local_ipv4(const std::string& target)
{
    net::io_context context;
    net::ip::udp::socket socket(context);
    socket.open(net::ip::udp::v4());
    socket.connect({net::ip::make_address_v4(target), 48899});
    return socket.local_endpoint().address().to_string();
}

void serve(Gateway& gateway, const ServerSettings& settings)
{
    if (settings.http_port == settings.modbus_port && settings.web_address == settings.modbus_address) {
        throw std::invalid_argument("HTTP and Modbus TCP require separate endpoints");
    }
    net::io_context context;
    const tcp::endpoint web_endpoint(net::ip::make_address_v4(settings.web_address), settings.http_port);
    const tcp::endpoint modbus_endpoint(net::ip::make_address_v4(settings.modbus_address), settings.modbus_port);
    tcp::acceptor web_listener(context, web_endpoint);
    ModbusListener modbus(context, gateway, modbus_endpoint);
    Web web(gateway, settings, modbus);
    HttpSessions web_sessions;
    const auto web_client = [&](tcp::socket& socket) {
        boost::beast::flat_buffer buffer;
        http::request_parser<http::string_body> parser;
        parser.body_limit(512 * 1024);
        boost::system::error_code error;
        http::read(socket, buffer, parser, error);
        if (!error) {
            auto request = parser.release();
            auto result = web.handle(request);
            result.keep_alive(false);
            http::write(socket, result, error);
        }
    };
    accept_clients(web_listener, web_client, web_sessions);
    std::jthread cycles([&](std::stop_token stop) {
        auto next = Gateway::Clock::now() + output_image_period;
        while (!stop.stop_requested()) {
            std::this_thread::sleep_until(next);
            if (stop.stop_requested()) break;
            gateway.cycle();
            next += output_image_period;
            const auto now = Gateway::Clock::now();
            if (next <= now) next = now + output_image_period;
        }
    });
    net::steady_timer drain(context);
    std::function<void()> drain_sessions;
    drain_sessions = [&] {
        if (web_sessions.empty()) { context.stop(); return; }
        drain.expires_after(std::chrono::milliseconds(50));
        drain.async_wait([&](boost::system::error_code error) { if (!error) drain_sessions(); });
    };
    net::signal_set signals(context, SIGINT, SIGTERM, SIGHUP);
    signals.async_wait([&](boost::system::error_code error, int) {
        if (error) return;
        web.request_stop();
        boost::system::error_code ignored;
        web_listener.close(ignored);
        modbus.stop();
        web_sessions.stop();
        drain_sessions();
    });
    std::cout << "Web http://" << web_endpoint << "  Modbus TCP " << modbus_endpoint << std::endl;
    context.run();
    web_sessions.join();
    cycles.request_stop();
    cycles.join();
    try { gateway.deactivate(); }
    catch (const std::exception& error) { std::cerr << "Gateway shutdown: " << error.what() << '\n'; }
}
}
