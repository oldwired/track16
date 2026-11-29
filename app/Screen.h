// Track16's screen, in freesp16's design (app/Theme.h): a juce::Component tree on freesp16's 1280 × 768 lpx canvas,
// scaled to the 800 × 480 LCD, plus a GL scene (the pattern "digital rain") drawn under it.
//
//   status row    TRACK16 › PLAYER | LIBRARY · the last event · fps, DSP · MIDI IN OUT · FILTER · NOTES · PLAY
//   context bar   ↩ · ORDER | ROW · SPEED | BPM · title · the four pad modes (FILTER, MUTE, LOOP, PLAY/KIT)
//   body          PLAYER: the rain (GL, see buildRain), or the OUTS page in the OUTS pad mode · LIBRARY: the module
//                 list on the stick
//   knob strip    TEMPO, PITCH, STEREO, INTERP, GAIN, VIEW (knobs 1–6)
//
// Controls (handle()): see the mapping in the README. Main thread only, except the loader thread, which reads and
// parses modules (loadSong) so the screen and the pad releases never wait for a load.
#pragma once

#include "app/Library.h"
#include "app/Midi.h"
#include "app/Player.h"

#include "controls/LampRules.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace app
{
// The GL scene, in LCD pixels (800 × 480), premultiplied ARGB colours.
struct SceneRect
{
    float x, y, w, h;
    std::uint32_t argb;
};
// A character of the glyph atlas (printable ASCII in JetBrains Mono, kGlyphW × kGlyphH texels, drawn 1:1 at whole
// pixels): ch | kBold for the bold face.
constexpr int kGlyphW = 8, kGlyphH = 15;
constexpr unsigned char kBold = 0x80;
struct SceneGlyph
{
    float x, y, w, h;
    char ch;
    std::uint32_t argb;
};
struct SceneInput
{
    double nowMs = 0;
    juce::Colour background;
    const std::vector<SceneRect>* rects = nullptr;   // under the glyphs
    const std::vector<SceneGlyph>* glyphs = nullptr;
    const std::vector<SceneRect>* overlay = nullptr; // over the glyphs
};

struct ScreenConfig
{
    std::vector<std::string> roots; // where to look for modules
    bool autoplay = false;          // play the first module at start
    int stereoSeparation = 100, interpolation = 4;
    int outStems = 4;               // instances for the single outs (out_stems)
    std::string outsDefault;        // the single outs' layout for modules without their own (outs=, app/Outs.h)
    std::string dataDir;            // per-module layouts go to <dataDir>/outs/
    int rowsPerBeat = 0;            // rows per MIDI beat for modules without their own choice; 0: auto (beatAuto)
};

class Screen final : public juce::Component
{
public:
    static constexpr int kWidth = 800, kHeight = 480;

    Screen(Player& player, Midi& midi, ScreenConfig config);
    ~Screen() override;

    struct Status
    {
        std::string platform, renderer, audio;
    };
    void setStatus(const Status&);

    bool handle(const io::ControlEvent& e, double nowMs);
    void midiIn(const MidiMessageIn&, double nowMs);
    void frame(double nowMs, float fps);            // once per frame, before the renderer draws
    void lamps(io::LampFrame&, double nowMs) const; // the panel's lamps for this frame
    SceneInput scene(double nowMs) const;
    void start();                                   // after audio started: scan the stick, autoplay

    std::function<void()> onQuit; // SHIFT + BACK
    // SHIFT + HOME: the next frame to this PNG file. Whoever writes it reports the outcome with screenshotDone().
    std::function<void(const std::string&)> onScreenshot;
    void screenshotDone(const std::string& path, bool ok, const std::string& error); // any thread
    static constexpr const char* kShotBusy = "still writing the last one"; // the error of one refused for that

private:
    struct Canvas;
    struct StatusRow;
    struct ContextBar;
    struct Browser;
    struct KnobStrip;
    struct OutsPage;
    enum class View { Player, Library };
    enum class Density { Auto, Full, Wide, Medium, Compact, Rain }; // the rain: 14, 10, 6, 3, 1 characters a column

    void setView(View);
    void loadEntry(int index, bool play); // asks the loader thread; frame() takes the result
    void loaderThread();
    void proberThread(std::vector<std::string> paths); // the library's format, channels and length, in the background
    void takeProbed();
    void takeLoaded();
    void setPadMode(PadMode mode, bool samePressed);
    int pageCount() const;
    void padPress(int pad0, int velocity, bool fromReader, double nowMs);
    void midiControl(int cc, int value, double nowMs); // a controller on the MIDI control channel
    void padRelease(int pad0, double nowMs);
    void padsResync(double nowMs); // once per frame: hits the player counted but no UI event brought
    void event(const juce::String& text);
    // the single outs: the layout of the module that plays, its file, editing it
    void loadLayout();
    void saveLayout();
    int utilityJack(std::uint8_t dest) const;  // the first jack of `dest` that carries no channels (−1: none)
    int leaveJack(int jack0);                  // the channels on a jack that stopped carrying channels → MAIN; how many
    void cycleJackSource(int jack0, double nowMs); // CH → CLEAN → RETURN → CLICK
    // a state file: handed to the writer thread (writes a temp file, then renames it over the file; a failure is logged
    // as `tag` and shown as "<shown> NOT SAVED"); `dirs` are made first
    void writeState(const std::string& file, const std::string& text, const char* tag, const char* shown,
                    std::vector<std::string> dirs);
    bool pendingState(const std::string& file, std::string& text); // the text of a write not done yet, if any
    void writerThread();
    void changeLayout(const juce::String& what, double nowMs);
    void setChannelDest(int channel, std::uint8_t dest);
    void outsStep(int step0, double nowMs); // a STEP key in the OUTS pad mode
    void outsTouch(juce::Point<float> at, double nowMs);
    bool outsVisible() const;
    // rows per MIDI beat: auto from the module's first row, or the one chosen with TEMPO (saved per module in
    // <dataDir>/rows_per_beat.txt)
    int beatAuto(const SongData&) const;
    void applyBeat(const SongData&, const std::string& key, bool log);
    void stepBeat(int dir, bool backToAuto);
    bool beatKnob() const; // TEMPO sets the rows per beat: following a clock, or one comes in
    void loadBeats();
    void saveBeats();
    void buildRain(double nowMs);
    void screenshot(); // SHIFT + HOME: <dataDir>/screenshots/track16-NNN.png

    Player& player_;
    Midi& midi_;
    ScreenConfig config_;
    Library library_;
    std::unique_ptr<Canvas> canvas_;
    StatusRow* status_ = nullptr;
    ContextBar* context_ = nullptr;
    Browser* browser_ = nullptr;
    KnobStrip* knobs_ = nullptr;
    OutsPage* outsPage_ = nullptr;

    View view_ = View::Library;
    Density density_ = Density::Auto;
    std::shared_ptr<const SongData> song_;
    std::unique_ptr<Song> pending_; // waiting for the player to take it
    // The module's key for its saved state (the layout, the rows per beat): its path in the library ("folder/name"),
    // of the one playing and of the pending one. For a module in the root it is the bare file name, the key 0.3.0
    // used for every module (still read as a fallback).
    std::string songKey_, pendingKey_;
    bool pendingBeatLogged_ = false;
    int requestedIndex_ = -1; // the last module asked for (PATTERN / SCENE step from it)
    // the loader thread
    struct LoadJob
    {
        int index = -1;
        std::uint64_t serial = 0; // loadSerial_ when it was asked for: a result of an older request is dropped
        std::string path, key;
        bool play = false, stems = false;
        int sampleRate = 44100, outStems = 0;
    };
    struct Loaded
    {
        LoadJob job;
        std::unique_ptr<Song> song;
        std::string error;
        double ms = 0;
    };
    std::thread loader_;
    std::mutex loadMutex_;
    std::condition_variable loadWake_;
    bool loadQuit_ = false, loadWanted_ = false;
    std::uint64_t loadSerial_ = 0;
    LoadJob loadJob_;
    std::unique_ptr<Loaded> loaded_;
    std::vector<std::unique_ptr<Loaded>> loadTrash_; // results dropped on the message thread, freed by the loader
    int lastMeasurements_ = 0;
    // the writer thread: state files, off the message thread (an fsync on a slow stick takes up to hundreds of ms); the
    // latest text per file wins, and ~Screen writes everything still waiting before it returns
    struct StateWrite
    {
        std::string text;
        const char* tag = "";
        const char* shown = "";
        std::vector<std::string> dirs;
    };
    std::thread writer_;
    std::mutex writeMutex_;
    std::condition_variable writeWake_;
    bool writeQuit_ = false;
    std::map<std::string, StateWrite> writes_;     // file → waiting
    std::string writingFile_;                      // the one being written, and its text
    std::string writingText_;
    std::vector<std::string> writeFailed_;         // the messages for frame() to show
    // the prober thread
    std::thread prober_;
    std::atomic<bool> probeQuit_ {false};
    std::mutex probeMutex_;
    std::vector<std::pair<int, ModuleInfo>> probed_; // done since the last frame
    // Pad hits as the player numbers them (Player::push counts every hit; its release must name the same number):
    // padSeen_ the newest hit this screen has seen pressed, padHit_ the one each held pad is, padBehindMs_ since when
    // the player has counted hits this screen never saw (−1: none), so a lost UI event cannot strand a pad for good.
    std::array<std::uint16_t, 16> padSeen_ {}, padHit_ {};
    std::array<double, 16> padBehindMs_ {};
    bool shift_ = false;
    bool driveSeen_ = false, stripHold_ = false;
    int stripMode_ = 0; // Player::StripPitch
    // The order page on the STEP keys (SHIFT + STEP n picks one); it follows the playing order when that moves to another
    // page. followOrder_: the playing order last seen (−1: none yet, after a load).
    int orderPage_ = 0, followOrder_ = -1;
    std::uint64_t mutes_ = 0, solos_ = 0;
    std::uint64_t padsHeld_ = 0;
    std::uint32_t stepsHeld_ = 0; // STEP keys down (bit 0 = STEP 1)
    outs::Layout layout_, outsShown_;
    std::string layoutFile_;
    bool layoutDirty_ = false;
    // module key → rows per beat chosen with TEMPO; 0: the automatic choice, written only to override an entry under
    // the bare file name (the key of 0.3.0 and before, still read)
    std::map<std::string, int> beats_;
    bool beatsDirty_ = false;
    double beatsSaveMs_ = 0;
    double layoutSaveMs_ = 0, outsMeterMs_ = 0;
    double lastFrameMs_ = 0;
    static constexpr double kEventMs = 4000; // how long a message stays in the status row
    double eventUntilMs_ = 0;
    juce::String statusBase_;
    std::array<double, 16> padHitMs_ {};
    // every channel of the module, also past the 64 the pads and the engine's masks reach
    std::vector<float> peakHold_; // the rain's level peaks, and when each was reached
    std::vector<double> peakHeldMs_;
    // screenshots: the one asked for (until its writer reports, or a timeout), and the reports (from the writer's thread)
    std::string shotPath_;
    double shotAskedMs_ = 0;
    std::mutex shotMutex_;
    std::vector<std::pair<std::string, std::string>> shotDone_; // path, error ("" = written)
    double lastRainMs_ = 0;
    // the scene
    std::vector<SceneRect> rects_, overlay_;
    std::vector<SceneGlyph> glyphs_;
};
} // namespace app
