// Host tests of the hardware layer's device-independent parts (no ALSA device, no panel, no unit): the panel frame
// codec (CRC, pads through the velocity curve, encoders, the pots' deadband and end stops, the TX lamp frame), the
// touch strip codec, the pad velocity curve, the SPSC queue, the analog board's HP CUTOFF DAC code and AlsaOutput's
// audio_map parser (when the build machine has the ALSA headers). Exit code 1 when a check fails.
//   hw_test
#include "common/SpscQueue.h"
#include "controls/PadCurve.h"
#include "imx6/AnalogBoard.h"
#include "imx6/PanelCodec.h"
#include "imx6/StripCodec.h"
#ifdef HW_TEST_ALSA
#include "common/AlsaOutput.h"
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace
{
int failures = 0;

#define CHECK(cond, ...)                                                                                                 \
    do                                                                                                                   \
    {                                                                                                                    \
        if (! (cond))                                                                                                    \
        {                                                                                                                \
            ++failures;                                                                                                  \
            std::printf("  FAIL %s: ", #cond);                                                                           \
            std::printf(__VA_ARGS__);                                                                                    \
            std::printf("\n");                                                                                           \
        }                                                                                                                \
    } while (0)

namespace panel = platform::imx6::panel;
using Kind = io::ControlEvent::Kind;

// An RX frame: header, everything idle, big-endian words, the CRC.
struct RxFrame
{
    std::uint8_t b[panel::kFrameBytes] {};
    RxFrame() { b[0] = panel::kRxHeader; }
    void word(int offset, int v)
    {
        b[offset] = static_cast<std::uint8_t>(v >> 8);
        b[offset + 1] = static_cast<std::uint8_t>(v & 0xff);
    }
    const std::uint8_t* seal()
    {
        const auto crc = panel::crcX25(b, panel::kCrcOffset);
        b[panel::kCrcOffset] = static_cast<std::uint8_t>(crc & 0xff);
        b[panel::kCrcOffset + 1] = static_cast<std::uint8_t>(crc >> 8);
        return b;
    }
};

std::vector<io::ControlEvent> of(const panel::EventBatch& batch, io::Control c)
{
    std::vector<io::ControlEvent> out;
    for (int i = 0; i < batch.count; ++i)
        if (batch.events[static_cast<std::size_t>(i)].control == c)
            out.push_back(batch.events[static_cast<std::size_t>(i)]);
    return out;
}

struct Triggers final : platform::TriggerSink
{
    std::vector<platform::TriggerNow> got;
    bool push(const platform::TriggerNow& t) noexcept override
    {
        got.push_back(t);
        return true;
    }
};

void testCrc()
{
    std::printf("panel CRC\n");
    const char* nine = "123456789";
    CHECK(panel::crcX25(reinterpret_cast<const std::uint8_t*>(nine), 9) == 0x906e, "CRC-16/X-25 check value");
    RxFrame f;
    CHECK(panel::rxFrameOk(f.seal()), "a sealed frame passes");
    f.b[10] ^= 1;
    CHECK(! panel::rxFrameOk(f.b), "a changed byte fails");
    f.seal();
    f.b[0] = panel::kTxHeader;
    CHECK(! panel::rxFrameOk(f.b), "the wrong header fails");
}

// MAIN VOLUME (not inverted): the deadband in the middle and the hysteresis at the end stops.
void testPots()
{
    std::printf("panel pots\n");
    const int offset = panel::kAnalog[1].offset;
    CHECK(panel::kAnalog[1].control == io::Control::MainVolume && ! panel::kAnalog[1].inverted, "table changed");
    panel::PanelDecoder d;
    panel::EventBatch batch;
    auto step = [&](int raw) {
        RxFrame f;
        f.word(offset, raw);
        batch.count = 0;
        d.decode(f.seal(), 0, batch);
        const auto e = of(batch, io::Control::MainVolume);
        return e.empty() ? -1 : e.back().value;
    };
    CHECK(step(0) == 0, "the first frame reports the pot");
    int events = 0;
    for (int i = 0; i < 20; ++i) // a pot resting across the end zone's edge (raw 2 ↔ 4)
        events += step(i % 2 ? 2 : 4) >= 0;
    CHECK(events == 0, "a pot resting at 2↔4 stays at the stop (%d events)", events);
    CHECK(step(5) == -1, "5 is still inside the stop's hysteresis");
    CHECK(step(6) == 6, "6 leaves the stop (end zone 2 + deadband 4)");
    CHECK(step(4) == -1, "a 2-LSB move is inside the deadband");
    CHECK(step(2) == 0, "reaching the stop is reported even under the deadband");
    CHECK(step(181) == 181, "a big move");
    events = 0;
    for (int i = 0; i < 20; ++i) // the 181 ↔ 183 rest noise
        events += step(i % 2 ? 181 : 183) >= 0;
    CHECK(events == 0, "rest noise in the middle (%d events)", events);
    CHECK(step(185) == 185, "a 4-LSB move passes");
    CHECK(step(1023) == 1023, "the top stop");
    events = 0;
    for (int i = 0; i < 20; ++i)
        events += step(i % 2 ? 1021 : 1019) >= 0;
    CHECK(events == 0, "a pot resting at 1019↔1021 stays at the top stop (%d events)", events);
    CHECK(step(1018) == -1, "1018 is still inside the top stop's hysteresis");
    CHECK(step(1017) == 1017, "1017 leaves the top stop");
    CHECK(step(1021) == 1023, "reaching the top stop");
}

void testPadsAndCounters()
{
    std::printf("panel pads and encoders\n");
    panel::PanelDecoder d;
    Triggers triggers;
    d.setTriggers(&triggers);
    panel::EventBatch batch;
    RxFrame f;
    f.word(panel::kCounters[0].offset, 0xfffe);
    d.decode(f.seal(), 0, batch);
    CHECK(of(batch, io::Control::Knob1).empty(), "the first frame is the counters' reference");

    batch.count = 0;
    f.word(panel::kCounters[0].offset, 0x0001); // wraps: +3
    f.word(panel::kPadPressureOffset, 874);     // pad 1 at the ceiling
    f.word(panel::kPadContactOffset, 100);
    d.decode(f.seal(), 1, batch);
    const auto knob = of(batch, io::Control::Knob1);
    CHECK(knob.size() == 1 && knob[0].kind == Kind::Turn && knob[0].value == 3, "encoder +3 across the wrap");
    const auto pad = of(batch, io::pad(1));
    CHECK(pad.size() == 1 && pad[0].kind == Kind::Press && pad[0].value == 127, "pad 1 hit at velocity 127");
    CHECK(triggers.got.size() == 1 && triggers.got[0].pad == 0 && triggers.got[0].velocity == 127,
          "the hit also went to the trigger sink");

    batch.count = 0;
    f.word(panel::kPadPressureOffset, 50); // below the release word (84)
    d.decode(f.seal(), 2, batch);
    const auto up = of(batch, io::pad(1));
    CHECK(up.size() == 1 && up[0].kind == Kind::Release, "pad 1 released");
}

void testTxFrame()
{
    std::printf("panel TX frame\n");
    panel::TxFrame t;
    t.finish();
    const std::uint8_t* b = t.data();
    const auto stored = static_cast<std::uint16_t>(b[panel::kCrcOffset] | b[panel::kCrcOffset + 1] << 8);
    CHECK(b[0] == panel::kTxHeader && b[panel::kTxMarkerOffset] == panel::kTxMarker, "header and marker");
    CHECK(panel::crcX25(b, panel::kCrcOffset) == stored, "CRC");
    CHECK(! t.setLamp(io::Control::Knob1, 0xffffff, 255), "an encoder has no lamp");
    const panel::TxFrame dark = t;
    CHECK(t.setLamp(io::pad(1), 0xffffff, 255) && ! (t == dark), "pad 1's lamp lights");
}

void testStrip()
{
    std::printf("strip codec\n");
    namespace strip = platform::imx6::strip;
    auto frame = [](int position, bool contact) {
        return std::array<std::uint8_t, strip::kFrameBytes> {static_cast<std::uint8_t>(0x7f - position),
                                                             static_cast<std::uint8_t>(contact ? 0x80 : 0), 0, 0};
    };
    const auto s = strip::decodeFrame(frame(50, true).data());
    CHECK(s.position == 50 && s.contact, "decodeFrame");
    strip::StripDecoder d;
    io::ControlEvent e {};
    CHECK(! d.decode(frame(10, false).data(), 0, e), "no contact, no event");
    CHECK(d.decode(frame(50, true).data(), 1, e) && e.kind == Kind::Touch && e.value == 50, "touch");
    CHECK(! d.decode(frame(50, true).data(), 2, e), "no change, no event");
    CHECK(d.decode(frame(60, true).data(), 3, e) && e.kind == Kind::Value && e.value == 60, "move");
    CHECK(d.decode(frame(0, false).data(), 4, e) && e.kind == Kind::Release && e.value == 60, "release at the last position");
}

void testPadCurve()
{
    std::printf("pad curve\n");
    const io::PadCurve linear;
    CHECK(linear.velocity(168) == 0 && linear.velocity(169) == 1, "the hit threshold");
    CHECK(linear.velocity(172) == 1 && linear.velocity(874) == 127 && linear.velocity(1023) == 127, "floor and ceiling");
    // The calibration's inverse: velocity v at floor + (v − 1) · (ceiling − floor) / 126.
    bool inverse = true;
    for (int v = 1; v <= 127; ++v)
        inverse = inverse && linear.velocity(172 + (v - 1) * (874 - 172) / 126) == v;
    CHECK(inverse, "Linear is the calibration's inverse");
    CHECK(linear.releaseWord() == 84, "release at half the threshold");
    CHECK(linear.velocity(-5) == 0 && linear.velocity(5000) == 127, "words are clamped");
    const io::PadCurve hard({}, {io::PadCurveShape::Hard3, 1, 8, 100}), soft({}, {io::PadCurveShape::Soft3, 1, 8, 100});
    CHECK(hard.velocity(523) < linear.velocity(523) && soft.velocity(523) > linear.velocity(523), "hard < linear < soft");
    bool monotonic = true;
    for (int w = 1; w <= io::PadCurve::kWordMax; ++w)
        monotonic = monotonic && hard.velocity(w) >= hard.velocity(w - 1) && soft.velocity(w) >= soft.velocity(w - 1)
                 && linear.pressure(w) >= linear.pressure(w - 1);
    CHECK(monotonic, "velocity and pressure never fall with the word");
    const io::PadCurve fixed({}, {io::PadCurveShape::Fixed, 1, 8, 90});
    CHECK(fixed.velocity(200) == 90 && fixed.velocity(1000) == 90 && fixed.velocity(100) == 0, "FIXED");
    const io::PadCurve high({}, {io::PadCurveShape::Linear, 3, 8, 100});
    CHECK(high.velocity(184) == 0 && high.velocity(185) > 0, "PAD THRESHOLD 3 raises the threshold by 16 words");
}

void testSpscQueue()
{
    std::printf("SPSC queue\n");
    platform::SpscQueue<int, 4> q;
    bool ok = true;
    for (int i = 0; i < 4; ++i)
        ok = ok && q.push(i);
    CHECK(ok && ! q.push(4), "holds exactly its capacity");
    int v = -1;
    CHECK(q.pop(v) && v == 0 && q.push(4), "FIFO, and a pop frees a slot");
    bool order = true;
    for (int want = 1; want <= 4; ++want)
        order = order && q.pop(v) && v == want;
    CHECK(order && ! q.pop(v), "in order, then empty");

    // Two threads: every value arrives once and in order.
    platform::SpscQueue<std::uint32_t, 64> shared;
    constexpr std::uint32_t kCount = 200000;
    std::thread producer([&] {
        for (std::uint32_t i = 0; i < kCount;)
            if (shared.push(i))
                ++i;
            else
                std::this_thread::yield();
    });
    std::uint32_t next = 0;
    bool inOrder = true;
    while (next < kCount)
    {
        std::uint32_t got = 0;
        if (shared.pop(got))
        {
            if (got != next)
                inOrder = false;
            ++next;
        }
        else
            std::this_thread::yield();
    }
    producer.join();
    CHECK(inOrder, "two threads: in order, none lost");
}

void testDacCode()
{
    std::printf("analog board DAC code\n");
    using Board = panel::AnalogBoard;
    CHECK(Board::dacCode(0) == Board::kDacMin && Board::dacCode(1023) == Board::kDacMax, "the factory span's ends");
    CHECK(Board::dacCode(-10) == Board::kDacMin && Board::dacCode(5000) == Board::kDacMax, "clamped");
    CHECK(Board::dacCode(512) == 414, "the cube law in the middle (%u)", Board::dacCode(512));
    bool monotonic = true;
    for (int i = 1; i <= 1023; ++i)
        monotonic = monotonic && Board::dacCode(i) >= Board::dacCode(i - 1);
    CHECK(monotonic, "never falls");
    CHECK(Board::dacWriteOk(0) && Board::dacWriteOk(2) && ! Board::dacWriteOk(-1), "write results");
    CHECK(Board::selectLevel(true) == 1 && Board::selectLevel(false) == 0, "select line levels");
}

#ifdef HW_TEST_ALSA
void testPortMap()
{
    std::printf("audio_map parser\n");
    using platform::AudioPort;
    namespace common = platform::common;
    auto map = common::mainOnly(0, 1);
    CHECK(common::parsePortMap("main:12/14,out34:8/10,", map), "parses");
    CHECK(map[0].left == 12 && map[0].right == 14 && map[1].left == 8 && map[1].right == 10 && map[2].left == -1,
          "applied over the base");
    CHECK(common::parsePortMap("out34:-1/-1", map) && map[1].left == -1 && map[1].right == -1, "-1/-1 = absent");
    CHECK(common::parsePortMap("", map) && map[0].left == 12, "empty = unchanged");
    const auto before = map;
    for (const char* bad : {"main:12", "main/12:14", "nope:1/2", "main:1/-1", "main:64/1", "main:1x/2", "main:1/2x",
                            "main:-2/1", "main:1/2,phones"})
    {
        CHECK(! common::parsePortMap(bad, map), "\"%s\" is refused", bad);
        bool same = true;
        for (std::size_t i = 0; i < map.size(); ++i)
            same = same && map[i].left == before[i].left && map[i].right == before[i].right;
        CHECK(same, "\"%s\" leaves the map unchanged", bad);
    }
}
#endif
} // namespace

int main()
{
    testCrc();
    testPots();
    testPadsAndCounters();
    testTxFrame();
    testStrip();
    testPadCurve();
    testSpscQueue();
    testDacCode();
#ifdef HW_TEST_ALSA
    testPortMap();
#else
    std::printf("audio_map parser: skipped (no ALSA headers on this build machine)\n");
#endif
    std::printf(failures == 0 ? "hw_test: all checks passed\n" : "hw_test: %d check(s) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
