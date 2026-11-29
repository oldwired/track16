// Track16: start the hardware, then one loop per display frame (60 Hz).
//
//   1. the platform and the settings; all CPU cores (the boot menu starts apps pinned to core 0)
//   2. JUCE (no windows: see app/Theme.h), the player on the codec, the panel / strip / touch, the lamps, MIDI, the
//      screen; then the module library on the stick
//   3. every frame: control events → screen, MIDI → screen, screen.frame(), the lamps, GlDisplay::draw()
//   4. quit on SHIFT + BACK or SIGTERM (the boot menu stops apps that way); exit code 0 brings the boot menu back
//
// Settings: key=value lines in <stick>/track16.conf (the boot menu exports them as TRACK16_<KEY>) or in the data
// folder's track16.conf. Track16 reads:
//   audio=0|1  midi=0|1  stat=<seconds>
//   modules=<folder>            where to look for modules (default: the stick)
//   autoplay=0|1                play the first module at start
//   stereo=<0…200>  interp=1|2|4|8   libopenmpt's stereo separation (%) and interpolation taps
//   rows_per_beat=auto|<n>      rows per MIDI beat (clock, beat quantize, BPM): auto per module, or 1, 2, 3, 4, 6, 8, 12
//   strip_pitch=<1…12>          the PITCH strip's range in semitones each way (default 12)
//   midi_out=all|din|usb|none   midi_clock=0|1  midi_notes=0|1  midi_offset_ms=<ms>
//   midi_sync=0|1               follow an external clock and its Start / Continue / Stop / Song Position (default 1)
//   midi_sync_offset_ms=<ms>    moves the rows against that clock (positive: later)
//   midi_in_notes=channels|selected|off   what MIDI notes play (default channels: MIDI channel n = module channel n)
//   midi_kit_channel=<0…16>     the channel that plays instruments by note (36 = instrument 1; default 10, 0 = none)
//   midi_control_channel=<0…16> the channel of the remote pads and controllers (default 16, 0 = none)
//   midi_bend_range=<semitones> pitch bend range (default 2)
//   filter_latency=<frames>     the analog filter loop's latency (default: measured at start)
//   filter_send_gain=<0…1>      the filter send's fixed gain (default 0.5, −6 dB; the return is brought back by 1/gain)
//   main_gain=<0.1…1>           the main DAC's fixed gain (default 0.5, −6 dB as the stock firmware: headroom for DRIVE)
//   out_stems=<0…6>             libopenmpt instances for the single outs OUT 3–8 (default 4; each costs CPU and memory)
//   outs=<layout>               the single outs' layout for modules without their own (app/Outs.h), e.g.
//                               "src=ch,ch,ch,ch,clean,click 1=3-4 2=3-4"
//   mute_to=3-4|5-6|7-8|3…8|off where muted channels play instead of MAIN (default 3-4; off: a mute silences them)
//   mlock=0|1|2                 lock the memory mapped at start (1, default), also all later memory (2), or nothing (0)
// and passes the rest to the platform (audio_period, audio_periods, filter_loop, …: hw/imx6/Imx6Platform.cpp).
#include "app/GlDisplay.h"
#include "app/Log.h"
#include "app/Midi.h"
#include "app/Player.h"
#include "app/Screen.h"
#include "app/Theme.h"

#include "Platform.h"
#include "ProjectIdentity.h"

#include <libopenmpt/libopenmpt.hpp>

#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

extern char** environ;

namespace app
{
namespace
{
std::atomic<bool> stopSignal {false};

std::string trim(std::string s)
{
    const auto b = s.find_first_not_of(" \t\r"), e = s.find_last_not_of(" \t\r");
    return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
}

// Defaults, then the file's key=value lines, then <PREFIX>_<KEY> variables (keys are lower case).
platform::Settings loadSettings(const std::string& file)
{
    platform::Settings s {{"audio", "1"}, {"midi", "1"}, {"stat", "10"}, {"filter_loop", "1"}, {"audio_period", "128"},
                          {"audio_periods", "3"}, {"stereo", "100"}, {"interp", "4"}, {"rows_per_beat", "auto"},
                          {"midi_out", "all"}, {"midi_clock", "1"}, {"midi_notes", "0"}, {"midi_offset_ms", "0"},
                          {"midi_sync", "1"}, {"midi_sync_offset_ms", "0"}, {"midi_in_notes", "channels"}, {"midi_kit_channel", "10"},
                          {"midi_control_channel", "16"}, {"midi_bend_range", "2"},
                          {"autoplay", "0"}, {"modules", ""}, {"filter_latency", "0"}, {"filter_send_gain", "0.5"}, {"main_gain", "0.5"},
                          {"mute_to", "3-4"}};
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);)
        if (const auto eq = line.find('='); eq != std::string::npos && trim(line).rfind('#', 0) != 0)
        {
            auto key = trim(line.substr(0, eq));
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            s[key] = trim(line.substr(eq + 1));
        }
    const std::string prefix = std::string(identity::envPrefix) + "_";
    for (char** e = environ; *e != nullptr; ++e)
    {
        const std::string var = *e;
        const auto eq = var.find('=');
        if (var.rfind(prefix, 0) != 0 || eq == std::string::npos)
            continue;
        auto key = var.substr(prefix.size(), eq - prefix.size());
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        s[key] = var.substr(eq + 1);
    }
    return s;
}

void logMidi(const std::string& lines)
{
    for (std::size_t a = 0, b; a < lines.size(); a = b + 1)
        logLine("%s", lines.substr(a, (b = lines.find('\n', a)) - a).c_str());
}

int number(const platform::Settings& s, const char* key, int fallback)
{
    const auto it = s.find(key);
    return it == s.end() || it->second.empty() ? fallback : std::atoi(it->second.c_str());
}

// Every core for this process (the boot menu's runner inherits init's mask 0x1); the audio thread then pins itself
// to the last core (app/Player.cpp).
void useAllCores()
{
    const long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    cpu_set_t set;
    CPU_ZERO(&set);
    for (long i = 0; i < cpus && i < CPU_SETSIZE; ++i)
        CPU_SET(static_cast<int>(i), &set);
    const bool ok = sched_setaffinity(0, sizeof set, &set) == 0;
    logLine("CPU %ld cores, affinity %s", cpus, ok ? "all" : "unchanged");
}

// The binary is demand-paged from the USB stick: a code path the audio thread has not run yet would page-fault on USB
// I/O (tens of ms) in the middle of a period. mlock=1 (the default) locks what is mapped now, which is all of the
// executable (libopenmpt and libstdc++ are linked in statically) and the shared libraries it was started with
// (libasound, libc, …); the 7–8 MB of code are read from the stick once, here. Not MCL_FUTURE by default: the unit has
// no swap, so later heap (the libopenmpt instances, several per module) is resident anyway, but MCL_FUTURE would also
// fault in every thread's whole stack reservation (8 MB each) and the GPU driver's mappings at once, and under a finite
// RLIMIT_MEMLOCK (not root) it turns a later allocation that crosses the limit into a failed malloc. mlock=2 adds it.
// Never fatal: a refusal (no CAP_IPC_LOCK, RLIMIT_MEMLOCK too small) is logged and the app runs unlocked.
void lockMemory(const platform::Settings& settings)
{
    const int mode = number(settings, "mlock", 1);
    if (mode <= 0)
    {
        logLine("MLOCK off");
        return;
    }
    const int flags = mode >= 2 ? MCL_CURRENT | MCL_FUTURE : MCL_CURRENT;
    rlimit limit {};
    getrlimit(RLIMIT_MEMLOCK, &limit);
    const auto mb = [](rlim_t v) { return v == RLIM_INFINITY ? std::string("unlimited") : std::to_string(v >> 20) + " MB"; };
    if (mlockall(flags) == 0)
        logLine("MLOCK ok (%s), RLIMIT_MEMLOCK %s", mode >= 2 ? "current + future" : "current", mb(limit.rlim_cur).c_str());
    else
        logLine("MLOCK failed: %s (RLIMIT_MEMLOCK %s); running unlocked", std::strerror(errno), mb(limit.rlim_cur).c_str());
}

int run()
{
    installCrashLog();
    nameThisThread("app-main");
    signal(SIGTERM, [](int) { stopSignal = true; });
    signal(SIGINT, [](int) { stopSignal = true; });
    signal(SIGPIPE, SIG_IGN);
    const double start = nowMs();

    // 1. The platform and the settings.
    auto machine = platform::createPlatform();
    auto settings = loadSettings(machine->paths().settingsFile);
    machine->configure(settings);
    logLine("START %s %s (%s) pid=%d", identity::displayName, identity::version, identity::id, static_cast<int>(getpid()));
    logLine("LIBOPENMPT %s", openmpt::string::get("library_version").c_str());
    logLine("PLATFORM %s", machine->describe().c_str());
    logLine("SETTINGS file=%s", machine->paths().settingsFile.c_str());
    useAllCores();
    lockMemory(settings);

    // 2. JUCE and the parts.
    juce::ScopedJuceInitialiser_GUI juce; // this thread is JUCE's message thread
    theme::installFonts();
    struct FontsRelease { ~FontsRelease() { theme::releaseFonts(); } } fontsRelease; // after the screen is gone

    Player player;
    player.stereoSeparation = number(settings, "stereo", 100);
    player.interpolation = number(settings, "interp", 4);
    player.stripPitchRange = static_cast<float>(std::clamp(number(settings, "strip_pitch", 12), 1, 12));
    player.midiClock = settings["midi_clock"] == "1";
    player.midiNotes = settings["midi_notes"] == "1";
    player.midiOffsetMs = number(settings, "midi_offset_ms", 0);
    player.midiSync = settings["midi_sync"] != "0";
    player.midiSyncOffsetMs = number(settings, "midi_sync_offset_ms", 0);
    player.midiInNotes = settings["midi_in_notes"] == "off"        ? Player::NotesOff
                         : settings["midi_in_notes"] == "selected" ? Player::NotesSelected
                                                                   : Player::NotesChannels;
    player.midiKitChannel = std::clamp(number(settings, "midi_kit_channel", 10), 0, 16);
    player.midiControlChannel = std::clamp(number(settings, "midi_control_channel", 16), 0, 16);
    player.midiBendRange = static_cast<float>(std::clamp(number(settings, "midi_bend_range", 2), 0, 24));
    player.muteTo = outs::parseDest(settings["mute_to"]); // anything but a jack or pair ("off"): a real mute

    // Before the audio starts (the audio thread reads them from its first period).
    Midi midi(player, settings["midi_out"]);
    player.setMidi(&midi);
    if (const double g = std::strtod(settings["main_gain"].c_str(), nullptr); g > 0.01) // the hardware's main/PHONES DAC gain
        player.setOutputGain(static_cast<float>(g));
    if (const double g = std::strtod(settings["filter_send_gain"].c_str(), nullptr); g > 0.01) // the hardware's send gain
        player.setReturnGain(static_cast<float>(1.0 / std::min(g, 1.0)));
    if (const int latency = number(settings, "filter_latency", 0); latency > 0)
        player.setFixedLatency(latency);

    std::vector<std::unique_ptr<platform::AudioDevice>> audioDevices;
    platform::AudioDevice* audio = nullptr;
    if (settings["audio"] == "1")
    {
        audioDevices = machine->audioDevices();
        for (auto& device : audioDevices)
        {
            std::string info;
            if (device->start(platform::AudioConfig {}, player, info))
            {
                logLine("AUDIO ok %s", info.c_str());
                audio = device.get();
                const auto st = device->stats();
                // The buffer the driver granted (AlsaOutput clamps audio_periods to 2–8, the driver rounds).
                player.audioLatencyFrames = static_cast<int>(st.bufferFrames > 0 ? st.bufferFrames
                                                             : st.periodFrames * static_cast<unsigned>(number(settings, "audio_periods", 3)));
                break;
            }
            logLine("AUDIO %s unavailable: %s", std::string(device->id()).c_str(), info.c_str());
        }
    }

    auto inputs = machine->controlSources({&player}); // pad hits and strip moves go straight to the player
    for (auto& input : inputs)
    {
        std::string info;
        const bool ok = input->start(info);
        logLine("INPUT %s %s %s", std::string(input->id()).c_str(), ok ? "ok" : "FAILED", info.c_str());
    }
    auto lamps = machine->lamps(); // null on a desktop

    if (settings["midi"] == "1")
    {
        std::string log;
        midi.refresh(&log);
        logMidi(log);
    }

    ScreenConfig screenConfig;
    if (! settings["modules"].empty())
        screenConfig.roots.push_back(settings["modules"]);
    if (char cwd[512]; getcwd(cwd, sizeof cwd) != nullptr) // the boot menu starts apps in the stick's root
        screenConfig.roots.push_back(cwd);
    for (const auto& m : machine->paths().usbMounts)
        screenConfig.roots.push_back(m);
    screenConfig.roots.push_back("/media/usb1/sda1");
    screenConfig.autoplay = settings["autoplay"] == "1";
    screenConfig.stereoSeparation = player.stereoSeparation.load();
    screenConfig.interpolation = player.interpolation.load();
    screenConfig.outStems = std::clamp(number(settings, "out_stems", 4), 0, outs::kMaxStems);
    screenConfig.outsDefault = settings["outs"];
    screenConfig.dataDir = machine->paths().dataDir;
    screenConfig.rowsPerBeat = settings["rows_per_beat"] == "auto" ? 0 : Player::validRowsPerBeat(number(settings, "rows_per_beat", 4));
    Screen screen(player, midi, screenConfig);
    screen.onQuit = [] { platform::requestQuit(); };
    std::string error;
    auto display = machine->display(error); // the platform's display handles
    GlDisplay gl;                           // declared after the screen: destroyed before it
    const char* flavour = machine->id() == "imx6" ? "fb" : "x11";
    if (! gl.open(display->rendererEnv(), flavour, screen, error))
    {
        logLine("FATAL no display (%s): %s", flavour, error.c_str());
        return 2;
    }
    logLine("DISPLAY %s", gl.describe().c_str());
    screen.onScreenshot = [&gl](const std::string& path) { gl.capture(path); };
    screen.setStatus({std::string(machine->id()), std::string("gl-") + flavour,
                      audio != nullptr ? std::string(audio->id()) : std::string("no audio")});
    screen.start();

    // 3. The frame loop, paced by the display (eglSwapBuffers waits for vsync).
    std::vector<io::ControlEvent> events;
    std::vector<MidiMessageIn> midiIn;
    io::LampFrame lampFrame;
    const double statMs = 1000.0 * std::atof(settings["stat"].c_str());
    double lastStat = start, lastMidiScan = start, fpsFrom = start, lastRemeasure = start;
    std::uint64_t lastLoopDrops = ~0ull;
    float sendPeak = 0, returnPeak = 0; // the filter loop's peaks between STAT lines
    long frames = 0, fpsFrames = 0;
    float fps = 0;
    while (! stopSignal && ! platform::quitRequested())
    {
        const double now = nowMs();
        events.clear();
        for (auto& input : inputs)
            input->poll(events);
        for (const auto& e : events)
            screen.handle(e, now);
        if (settings["midi"] == "1")
        {
            if (now - lastMidiScan >= 1000.0) // MIDI hot-plug
            {
                std::string log;
                midi.refresh(&log);
                logMidi(log);
                lastMidiScan = now;
            }
            midiIn.clear();
            midi.poll(midiIn);
            for (const auto& m : midiIn)
                screen.midiIn(m, now);
        }
        juce::MessageManager::getInstance()->runDispatchLoopUntil(0); // juce::Timer, AsyncUpdater, callAsync

        screen.frame(now, fps);
        if (lamps)
        {
            screen.lamps(lampFrame, now);
            // The whole mix goes through the filter board's main path; single channels use the send/return loop.
            lamps->setFilterInsert(player.route() == FilterRoute::Master);
            io::apply(lampFrame, now, io::LampBrightness::Normal, *lamps); // sent on change (+ a 4 Hz heartbeat)
        }
        // The filter loop's latency: measured once the lamps have shown ACTIVE for a few frames (the lamp drives the
        // filter board's select line), and again after the loop dropped periods (at most every 10 s, when no route is on).
        if (frames == 3 || (! lamps && frames == 0))
            player.armMeasure();
        const auto audioNow = audio != nullptr ? audio->stats() : platform::AudioStats {};
        sendPeak = std::max(sendPeak, audioNow.loopSendPeak); // stats() hands each peak out once
        returnPeak = std::max(returnPeak, audioNow.loopReturnPeak);
        if (audio != nullptr && player.measurements() > 0 && audioNow.loopLive)
        {
            const auto drops = audioNow.loopDrops;
            if (drops != lastLoopDrops && now - lastRemeasure >= 10000.0)
            {
                if (lastLoopDrops != ~0ull)
                {
                    logLine("FILTER LOOP %llu dropped periods: measuring again", static_cast<unsigned long long>(drops - lastLoopDrops));
                    player.remeasure();
                }
                lastLoopDrops = drops;
                lastRemeasure = now;
            }
        }
        if (! gl.draw(screen.scene(now)))
        {
            logLine("FATAL the display surface is gone");
            break;
        }

        // Never faster than 60 Hz: the swap waits for vsync on the unit, but not on every desktop (Xvfb, some drivers).
        if (const double left = 1000.0 / 60.0 - (nowMs() - now); left > 1.0)
            usleep(static_cast<useconds_t>(left * 1000.0));

        if (++frames == 1 || frames == 60)
            logLine("FRAME %ld ok (%.0f ms after start)", frames, nowMs() - start);
        ++fpsFrames;
        if (nowMs() - fpsFrom >= 1000.0)
        {
            fps = static_cast<float>(1000.0 * fpsFrames / (nowMs() - fpsFrom));
            fpsFrom = nowMs();
            fpsFrames = 0;
        }
        if (statMs > 0 && now - lastStat >= statMs)
        {
            const auto& st = audioNow;
            const auto pos = player.position();
            const auto dbfs = [](float v) { return v > 1e-6f ? 20.0 * std::log10(static_cast<double>(v)) : -120.0; };
            static const char* const syncName[] = {"int", "wait", "ext", "lost"};
            logLine("STAT fps=%.0f dsp=%.1f%% dsp_max=%.1f%% xruns=%llu playing=%d order=%d row=%d route=%d outs=%d/%d%s loop_latency=%d%s"
                    " loop_live=%d loop_frames=%llu loop_drops=%llu send_peak=%.1fdB return_peak=%.1fdB midi_in=%d midi_out=%d midi_sent=%d sync=%s clock_bpm=%.2f sync_error=%.1fms rows_per_beat=%d",
                    static_cast<double>(fps), static_cast<double>(player.loadAverage() * 100), static_cast<double>(player.takeLoadMax() * 100),
                    static_cast<unsigned long long>(st.xruns), player.playing() ? 1 : 0, pos.order, pos.row, static_cast<int>(player.route()),
                    player.outStemsUsed(), player.outStemsTotal(), player.outsUnserved() != 0 ? " (pool full)" : "",
                    player.latencyFrames(), player.stems() ? (player.latencyMeasured() ? " (measured)" : " (fallback)") : " (no loop)",
                    st.loopLive ? 1 : 0, static_cast<unsigned long long>(st.loopFrames), static_cast<unsigned long long>(st.loopDrops),
                    dbfs(sendPeak), dbfs(returnPeak), midi.inputCount(), midi.outputCount(), midi.sentCount(),
                    syncName[std::clamp(player.syncState(), 0, 3)], static_cast<double>(player.clockBpm()), static_cast<double>(player.syncErrorMs()),
                    player.rowsPerBeat.load());
            sendPeak = returnPeak = 0;
            lastStat = now;
        }
    }

    // 4. Shut down: lamps off, then audio, MIDI, inputs.
    logLine("STOP after %.1f s, %ld frames", (nowMs() - start) / 1000.0, frames);
    if (lamps)
        io::apply(io::LampFrame {}, nowMs(), io::LampBrightness::Normal, *lamps);
    // MIDI: the player sends Stop and its note-offs, the sender writes them; then all notes off on every channel
    // (whatever else may hang on the followers), before the ports close.
    player.stop();
    usleep(100 * 1000);
    for (auto& device : audioDevices)
        device->stop();
    for (int c = 0; c < 16; ++c)
    {
        const std::uint8_t allOff[3] = {static_cast<std::uint8_t>(0xB0 | c), 123, 0};
        midi.send(allOff, 3);
    }
    midi.stop();
    for (auto& input : inputs)
        input->stop();
    return 0;
}
} // namespace
} // namespace app

int main() { return app::run(); }
