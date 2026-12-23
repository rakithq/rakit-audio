// Tests of the game parameters of a piece of music and the curves of its
// layers through the C API.
#include "golden_audio.hpp"
#include "mix_context.hpp"
#include "music_support.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::constant_wav;
using rakit::test::fight;
using rakit::test::fight_section;
using rakit::test::find_music;
using rakit::test::gain_of;
using rakit::test::load_modes;
using rakit::test::max_difference;
using rakit::test::MusicContext;
using rakit::test::near;
using rakit::test::ramp_from;
using rakit::test::ramp_wav;

namespace {

constexpr std::size_t length = rakit::test::fight_length;
// A layer with -96 dB is not exactly silent.
constexpr float tolerance = 1e-4F;

rkau_param_id find_param(const MusicContext& context, std::string_view name) {
    rkau_param_id param = 99;
    const rkau_result result = rkau_param_find(context.get(), name.data(), name.size(), &param);
    CHECK((result == RKAU_OK) == (param != 0));
    return param;
}

// Sets the parameter "danger" of the piece `piece`.
rkau_result set_danger(const MusicContext& context, float value, std::string_view piece = "fight") {
    return rkau_music_set_param(context.get(), find_music(context.get(), piece),
                                find_param(context, "danger"), value);
}

// The parameter "danger" from 0 to 1 with the keys `keys`.
std::string danger(std::string_view keys = {}) {
    return "params.danger = { range = [0, 1]" + std::string(keys) + " }\n";
}

// A layer with the sound file `file` whose volume goes in a straight line from
// `low` dB at the danger 0 to 0 dB at the danger 1.
std::string layer(std::string_view file, std::string_view low = "-96") {
    return "{ sound = '" + std::string(file) +
           "', curves = [{ param = 'danger', target = 'volume_db', points = [[0, " +
           std::string(low) + "], [1, 0]] }] }";
}

// The section `name` of the piece "fight" with the layers `layers`.
std::string layered(std::string_view name, std::string_view layers, std::string_view keys = {}) {
    return "[music.fight.sections." + std::string(name) + "]\nbars = 2\nlayers = [" +
           std::string(layers) + "]\n" + std::string(keys) + "\n";
}

// The last of the next 480 frames, after a mixer ramp of less than 10 ms.
float level_after(MusicContext& context) {
    return context.render(480).back();
}

// When the game sets the value: before a stop, between the stop and the next
// play, after that play, or one frame after the stop.
enum class Order : std::uint8_t { set_first, set_between, set_last, next_frame };

// Sets the value of a piece that only waited for its start, stops the music and
// plays the piece.
void check_unheard_piece(Order order) {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    context.add("silence.wav", constant_wav(0.0, length));
    CHECK(context.load("[music.quiet]\nbpm = 240\nbeats_per_bar = 2\nload = 'decoded'\n"
                       "[music.quiet.sections.calm]\nbars = 2\nfade_out = 0\n"
                       "layers = [{ sound = 'silence.wav' }]\n" +
                       fight("decoded", danger(", smoothing = 10, default = 1")) +
                       layered("calm", layer("one.wav", "-96"), "change_at = 'end'")) == RKAU_OK);
    CHECK(rkau_music_play(context.get(), find_music(context.get(), "quiet"), 0) == RKAU_OK);
    context.settle();
    static_cast<void>(context.render(480));
    // It waits for the end of the quiet piece.
    CHECK(context.play() == RKAU_OK);
    static_cast<void>(context.late_frame());
    if (order == Order::set_first) {
        CHECK(set_danger(context, 0.0F) == RKAU_OK);
    }
    CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    if (order == Order::next_frame) {
        static_cast<void>(context.late_frame());
    }
    if (order == Order::set_between || order == Order::next_frame) {
        CHECK(set_danger(context, 0.0F) == RKAU_OK);
    }
    CHECK(context.play() == RKAU_OK);
    if (order == Order::set_last) {
        CHECK(set_danger(context, 0.0F) == RKAU_OK);
    }
    for (int frame = 0; frame < 10; ++frame) {
        CHECK(near(context.late_frame().back(), 0.0));
    }
}

// An effect that updates its context once in the middle of a render call, as a
// game thread that runs at the same time as the audio thread.
struct UpdatingEffect {
    rkau_context* context = nullptr;
    int updates = 0;

    static rkau_result create(void* user_data, std::uint32_t /*sample_rate*/,
                              std::uint32_t /*channel_count*/, const float* /*settings*/,
                              const rkau_plugin_memory* /*memory*/, void** out_effect) noexcept {
        *out_effect = user_data;
        return RKAU_OK;
    }
    static void process(void* user_data, void* /*effect*/, float* /*frames*/,
                        std::uint32_t /*frame_count*/) noexcept {
        auto& self = *static_cast<UpdatingEffect*>(user_data);
        if (self.context != nullptr) {
            ++self.updates;
            CHECK(rkau_context_update(self.context, 0.01F) == RKAU_OK);
        }
    }
    static void destroy(void* /*user_data*/, void* /*effect*/,
                        const rkau_plugin_memory* /*memory*/) noexcept {}
};

} // namespace

TEST_CASE("a layer that the game turns up comes in at the place of the beat") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        context.add("one.wav", constant_wav(0.25, length));
        context.add("ramp.wav", ramp_wav(length));
        context.start(fight(mode, danger()) +
                      layered("calm", "{ sound = 'one.wav' }, " + layer("ramp.wav")));
        const std::vector<float> calm(length + 4800, 0.25F);
        CHECK(max_difference(context.render(calm.size()), calm) < tolerance);
        CHECK(set_danger(context, 1.0F) == RKAU_OK);
        context.update();
        // The volume ramp of the mixer.
        static_cast<void>(context.render(960));
        std::vector<float> both = ramp_from(4800 + 960, 9600);
        for (float& sample : both) {
            sample += 0.25F;
        }
        CHECK(max_difference(context.render(both.size()), both) < tolerance);
        // And out again.
        CHECK(set_danger(context, 0.0F) == RKAU_OK);
        context.update();
        static_cast<void>(context.render(960));
        CHECK(max_difference(context.render(4800), std::vector<float>(4800, 0.25F)) < tolerance);
    }
}

TEST_CASE("the volumes of a piece, a layer and its curves add") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    context.start(fight("decoded", "volume_db = -2\n" + danger(", default = 0.5") +
                                       "params.other = { range = [0, 1] }\n") +
                  layered("calm", "{ sound = 'one.wav', volume_db = -3, curves = ["
                                  "{ param = 'danger', target = 'volume_db', "
                                  "points = [[0, -20], [1, 0]] }, "
                                  "{ param = 'other', target = 'volume_db', "
                                  "points = [[0, -1], [1, -7]] }] }"));
    CHECK(near(level_after(context), gain_of(-2.0 - 3.0 - 10.0 - 1.0)));
    const rkau_music_id music = find_music(context.get(), "fight");
    CHECK(rkau_music_set_param(context.get(), music, find_param(context, "other"), 0.5F) ==
          RKAU_OK);
    context.update();
    CHECK(near(level_after(context), gain_of(-2.0 - 3.0 - 10.0 - 4.0)));
}

TEST_CASE("a parameter of the music moves over its smoothing time while the music plays") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    // The full range takes 0.2 seconds, which are 20 updates.
    context.start(fight("decoded", danger(", smoothing = 0.2")) +
                  layered("calm", layer("one.wav", "-20")));
    CHECK(near(level_after(context), gain_of(-20.0)));
    CHECK(set_danger(context, 1.0F) == RKAU_OK);
    for (int step = 0; step <= 20; ++step) {
        CHECK(near(level_after(context), gain_of(-20.0 + step)));
    }
    CHECK(near(level_after(context), 1.0));
    // It turns around on its way.
    CHECK(set_danger(context, 0.5F) == RKAU_OK);
    static_cast<void>(context.render(std::size_t{4} * 480));
    CHECK(set_danger(context, 1.0F) == RKAU_OK);
    CHECK(near(level_after(context), gain_of(-4.0)));
    CHECK(near(level_after(context), gain_of(-3.0)));
}

TEST_CASE("a parameter of the music is there at once while no music plays") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    CHECK(context.load(fight("decoded", danger(", smoothing = 10")) +
                       layered("calm", layer("one.wav", "-20"))) == RKAU_OK);
    CHECK(set_danger(context, 0.5F) == RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    context.settle();
    CHECK(near(level_after(context), gain_of(-10.0)));
    // The stop comes in the middle of a move, and the value stays.
    CHECK(set_danger(context, 1.0F) == RKAU_OK);
    CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
    context.update();
    static_cast<void>(context.render(960));
    CHECK(context.play() == RKAU_OK);
    context.settle();
    CHECK(near(level_after(context), 1.0));
}

TEST_CASE("a value that comes right after the end of the music is there at once") {
    for (const std::string_view keys : {"", "loop = false"}) {
        MusicContext context;
        context.add("one.wav", constant_wav(1.0, length));
        context.start(fight("decoded", danger(", smoothing = 10, default = 1")) +
                      layered("calm", layer("one.wav", "-96"), keys));
        CHECK(near(level_after(context), 1.0));
        if (keys.empty()) {
            CHECK(rkau_music_stop(context.get(), 0.0F) == RKAU_OK);
        }
        // The last update comes before the frame with the end.
        while (context.late_frame().back() != 0.0F) {
        }
        CHECK(set_danger(context, 0.0F) == RKAU_OK);
        CHECK(context.play() == RKAU_OK);
        for (int frame = 0; frame < 10; ++frame) {
            CHECK(near(context.late_frame().back(), 0.0));
        }
    }
}

TEST_CASE("a value is there at once when the player did not hear the piece yet") {
    for (const Order order :
         {Order::set_first, Order::set_between, Order::set_last, Order::next_frame}) {
        check_unheard_piece(order);
    }
}

TEST_CASE("a parameter moves over its smoothing time while one section follows another") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    UpdatingEffect effect;
    const std::string_view name = "updating";
    const rkau_effect_desc desc{
        .struct_size = sizeof(rkau_effect_desc),
        .name = name.data(),
        .name_length = name.size(),
        .settings = nullptr,
        .setting_count = 0,
        .user_data = &effect,
        .create = &UpdatingEffect::create,
        .process = &UpdatingEffect::process,
        .set_settings = nullptr,
        .destroy = &UpdatingEffect::destroy,
    };
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_OK);
    CHECK(context.load_mix("[bus.master]\neffects = [{ type = 'updating' }]\n") == RKAU_OK);
    context.start(fight("decoded", danger(", smoothing = 10")) +
                  layered("calm", layer("one.wav"), "next = 'battle'") +
                  layered("battle", layer("one.wav")));
    static_cast<void>(context.render(length - 480));
    CHECK(set_danger(context, 1.0F) == RKAU_OK);
    // The first section ends in this render call.
    effect.context = context.get();
    std::vector<float> block(std::size_t{960} * 2);
    CHECK(rkau_context_render(context.get(), block.data(), 960) == RKAU_OK);
    effect.context = nullptr;
    CHECK(effect.updates > 1);
    CHECK(near(level_after(context), 0.0));
    CHECK(near(level_after(context), 0.0));
}

TEST_CASE("a value that comes after the play and before the first frame is there at once") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    CHECK(context.load(fight("stream", danger(", smoothing = 10")) +
                       layered("calm", layer("one.wav", "-20"))) == RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    static_cast<void>(rkau_context_update(context.get(), 0.0F));
    CHECK(set_danger(context, 1.0F) == RKAU_OK);
    context.settle();
    CHECK(near(level_after(context), 1.0));
}

TEST_CASE("a value that comes while a section waits for its start is there from its first frame") {
    for (const std::string_view mode : load_modes) {
        MusicContext context;
        context.add("one.wav", constant_wav(1.0, length));
        context.add("silence.wav", constant_wav(0.0, length));
        context.start(fight(mode, danger(", default = 1")) +
                      layered("calm", "{ sound = 'silence.wav' }") +
                      layered("battle", layer("one.wav", "-20"), "change_at = 'beat'"));
        static_cast<void>(context.render(480));
        CHECK(context.play("battle") == RKAU_OK);
        context.settle();
        static_cast<void>(context.render(480));
        CHECK(set_danger(context, 0.0F) == RKAU_OK);
        CHECK(context.render(rakit::test::fight_beat - 960).back() == 0.0F);
        const std::vector<float> samples = context.render(480);
        CHECK(max_difference(samples, std::vector<float>(480, 0.1F)) < tolerance);
    }
}

TEST_CASE("the value of a parameter goes with the music to the next section") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    context.add("half.wav", constant_wav(0.5, length));
    context.start(fight("decoded", danger()) +
                  layered("calm", layer("one.wav", "-20"), "fade_out = 0") +
                  layered("battle", layer("half.wav", "-40"), "change_at = 'beat'"));
    static_cast<void>(context.render(480));
    CHECK(context.play("battle") == RKAU_OK);
    context.settle();
    // The section waits for its beat, and follows the game all the same.
    CHECK(set_danger(context, 0.5F) == RKAU_OK);
    CHECK(near(context.render(rakit::test::fight_beat - 480).back(), gain_of(-10.0)));
    CHECK(near(level_after(context), 0.5 * gain_of(-20.0)));
    CHECK(set_danger(context, 1.0F) == RKAU_OK);
    context.update();
    CHECK(near(level_after(context), 0.5));
}

TEST_CASE("each piece of music has its own value of a parameter") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    CHECK(context.load(fight("decoded", danger()) + layered("calm", layer("one.wav", "-20")) +
                       "[music.menu]\nbpm = 60\nparams.danger = { range = [0, 4] }\n"
                       "sections.main = { bars = 1, layers = [" +
                       layer("one.wav") + "] }\n") == RKAU_OK);
    CHECK(set_danger(context, 3.0F, "menu") == RKAU_OK);
    CHECK(set_danger(context, 3.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(context.play() == RKAU_OK);
    context.settle();
    CHECK(near(level_after(context), gain_of(-20.0)));
}

TEST_CASE("the game can set only a parameter that the piece has, in its range") {
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    CHECK(context.load("[events.a]\nsounds = ['one.wav']\nparams.speed = { range = [0, 1] }\n"
                       "params.ground = { values = ['grass'] }\n" +
                       fight("decoded", danger(", default = 0.5")) +
                       layered("calm", layer("one.wav", "-20"))) == RKAU_OK);
    CHECK(context.play() == RKAU_OK);
    context.settle();
    const rkau_music_id music = find_music(context.get(), "fight");
    const rkau_param_id param = find_param(context, "danger");
    const auto set = [&](rkau_music_id set_music, rkau_param_id set_param, float value) {
        return rkau_music_set_param(context.get(), set_music, set_param, value);
    };
    CHECK(rkau_music_set_param(nullptr, music, param, 1.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(set(0, param, 1.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(set(music + 1, param, 1.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(set(music, 0, 1.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(set(music, 99, 1.0F) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(set(music, find_param(context, "speed"), 1.0F) == RKAU_ERROR_NOT_FOUND);
    CHECK(set(music, find_param(context, "ground"), 1.0F) == RKAU_ERROR_NOT_FOUND);
    for (const float value : {
             -0.001F,
             1.001F,
             std::numeric_limits<float>::quiet_NaN(),
             std::numeric_limits<float>::infinity(),
         }) {
        CHECK(set(music, param, value) == RKAU_ERROR_INVALID_ARGUMENT);
    }
    context.update();
    CHECK(near(level_after(context), gain_of(-10.0)));
}

TEST_CASE("one parameter name has one kind in the events and the music") {
    const std::string music = fight("decoded", danger()) + layered("calm", layer("one.wav", "-20"));
    const std::string named = "[events.a]\nsounds = ['one.wav']\n"
                              "params.danger = { values = ['low', 'high'] }\n";
    MusicContext context;
    context.add("one.wav", constant_wav(1.0, length));
    CHECK(context.load(named + music) == RKAU_ERROR_INVALID_FILE);
    std::string messages = "error events.toml:8:8 the parameter 'danger' has values in another "
                           "event; one parameter name has one kind in all event files\n";
    CHECK(context.host.diagnostics.text() == messages);
    CHECK(find_param(context, "danger") == 0);
    CHECK(context.load(music, "music.toml") == RKAU_OK);
    CHECK(context.load(named, "more.toml") == RKAU_ERROR_INVALID_FILE);
    messages += "error more.toml:3:8 the parameter 'danger' has a range in another event or piece "
                "of music; one parameter name has one kind in all event files\n";
    CHECK(context.host.diagnostics.text() == messages);
    // The name can change its kind when no other file has it.
    const std::string plain = fight("decoded") + fight_section("calm", "one.wav");
    CHECK(context.change("music.toml", plain) == RKAU_OK);
    CHECK(find_param(context, "danger") == 0);
    CHECK(context.load(named, "more.toml") == RKAU_OK);
    CHECK(find_param(context, "danger") != 0);
}
