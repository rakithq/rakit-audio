// Tests of the effect plug-ins through the C API.
#include "global_new_counter.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"
#include "reload_support.hpp"
#include "test_host.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <vector>

using rakit::test::change_file;
using rakit::test::MixContext;
using rakit::test::ramp_at;
using rakit::test::TestContext;
using rakit::test::TestHost;

namespace {

// A test effect that multiplies each sample by its setting `gain`. It
// records its calls.
struct GainPlugin {
    // The state of one effect, in memory from the library.
    struct Effect {
        GainPlugin* plugin;
        float gain;
        std::uint32_t channel_count;
    };

    std::array<rkau_effect_setting, 1> settings{
        {
            {
                .name = "gain",
                .name_length = 4,
                .min_value = 0.0F,
                .max_value = 4.0F,
                .default_value = 1.0F,
            },
        },
    };
    int creates = 0;
    int destroys = 0;
    std::uint32_t sample_rate = 0;
    std::uint32_t channel_count = 0;
    std::vector<float> created_gains;
    // The settings of each set_settings() call, when the desc has it.
    bool settable = false;
    std::vector<float> set_gains;
    // The result of create(), when not RKAU_OK.
    rkau_result create_result = RKAU_OK;
    // When true, process() asks for memory with the memory functions that
    // create() got, and keeps the block in `process_block`.
    bool allocate_in_process = false;
    rkau_plugin_memory kept_memory{};
    void* process_block = &kept_memory;
    // When true, process() gives back memory with the memory functions
    // that create() got.
    bool deallocate_in_process = false;
    // What create() got for a block with an alignment that is not a power
    // of two.
    void* odd_alignment_block = &kept_memory;
    // When set, create() calls functions of this context and keeps their
    // results.
    rkau_context* reenter = nullptr;
    std::vector<rkau_result> reentry_results;

    static rkau_result create(void* user_data, std::uint32_t sample_rate,
                              std::uint32_t channel_count, const float* settings,
                              const rkau_plugin_memory* memory, void** out_effect) {
        auto* plugin = static_cast<GainPlugin*>(user_data);
        plugin->kept_memory = *memory;
        if (plugin->reenter != nullptr) {
            plugin->call_context();
        }
        if (plugin->create_result != RKAU_OK) {
            return plugin->create_result;
        }
        plugin->odd_alignment_block = memory->allocate(memory->user_data, 16, 3);
        void* block = memory->allocate(memory->user_data, sizeof(Effect), alignof(Effect));
        if (block == nullptr) {
            return RKAU_ERROR_OUT_OF_MEMORY;
        }
        ++plugin->creates;
        plugin->sample_rate = sample_rate;
        plugin->channel_count = channel_count;
        plugin->created_gains.push_back(settings[0]);
        *out_effect = new (block)
            Effect{.plugin = plugin, .gain = settings[0], .channel_count = channel_count};
        return RKAU_OK;
    }
    static void process(void* /*user_data*/, void* effect, float* frames,
                        std::uint32_t frame_count) {
        const auto* state = static_cast<const Effect*>(effect);
        GainPlugin* plugin = state->plugin;
        if (plugin->allocate_in_process) {
            plugin->process_block =
                plugin->kept_memory.allocate(plugin->kept_memory.user_data, 64, 8);
        }
        if (plugin->deallocate_in_process) {
            // The library must not use the pointer.
            plugin->kept_memory.deallocate(plugin->kept_memory.user_data, plugin, 64, 8);
        }
        const std::size_t samples = std::size_t{frame_count} * state->channel_count;
        for (std::size_t sample = 0; sample < samples; ++sample) {
            frames[sample] *= state->gain;
        }
    }
    static void set_settings(void* /*user_data*/, void* effect, const float* settings) {
        auto* state = static_cast<Effect*>(effect);
        state->gain = settings[0];
        state->plugin->set_gains.push_back(settings[0]);
    }
    static void destroy(void* user_data, void* effect, const rkau_plugin_memory* memory) {
        ++static_cast<GainPlugin*>(user_data)->destroys;
        memory->deallocate(memory->user_data, effect, sizeof(Effect), alignof(Effect));
    }

    [[nodiscard]] rkau_effect_desc desc(std::string_view name = "gain") {
        return rkau_effect_desc{
            .struct_size = sizeof(rkau_effect_desc),
            .name = name.data(),
            .name_length = name.size(),
            .settings = settings.data(),
            .setting_count = static_cast<std::uint32_t>(settings.size()),
            .user_data = this,
            .create = &GainPlugin::create,
            .process = &GainPlugin::process,
            .set_settings = settable ? &GainPlugin::set_settings : nullptr,
            .destroy = &GainPlugin::destroy,
        };
    }

    // Calls the game thread functions of `reenter` that a plug-in call
    // must not use.
    void call_context() {
        rkau_context* context = reenter;
        reenter = nullptr;
        const rkau_effect_desc other = desc("other");
        rkau_event_id event = 0;
        rkau_event_find(context, "step", 4, &event);
        rkau_instance instance = 0;
        reentry_results = {
            rkau_effect_register(context, &other),
            rkau_mix_load(context, "mix2.toml", 9),
            rkau_event_file_load(context, "events2.toml", 12),
            rkau_file_changed(context, "mix.toml", 8),
            rkau_event_play(context, event, &instance),
            rkau_context_update(context, 0.0F),
            rkau_context_destroy(context),
        };
    }

    // Registers the plug-in with the name "gain".
    void add_to(const MixContext& context) {
        const rkau_effect_desc gain = desc();
        REQUIRE(rkau_effect_register(context.get(), &gain) == RKAU_OK);
    }
};

// A test effect that adds its setting `value` to each sample, with no state.
struct AddPlugin {
    std::array<rkau_effect_setting, 1> settings{
        {
            {
                .name = "value",
                .name_length = 5,
                .min_value = -1.0F,
                .max_value = 1.0F,
                .default_value = 0.0F,
            },
        },
    };
    std::uint32_t channel_count = 2;
    // The value of each effect, in the order of the create() calls.
    std::array<float, 64> values{};
    std::size_t value_count = 0;

    // The effect is the address of its value.
    static rkau_result create(void* user_data, std::uint32_t /*sample_rate*/,
                              std::uint32_t channel_count, const float* settings,
                              const rkau_plugin_memory* /*memory*/, void** out_effect) {
        auto* self = static_cast<AddPlugin*>(user_data);
        self->channel_count = channel_count;
        if (self->value_count == self->values.size()) {
            return RKAU_ERROR_OUT_OF_MEMORY;
        }
        float& value = self->values.at(self->value_count++);
        value = *settings;
        *out_effect = &value;
        return RKAU_OK;
    }
    static void process(void* user_data, void* effect, float* frames, std::uint32_t frame_count) {
        const float value = *static_cast<const float*>(effect);
        const std::size_t samples =
            std::size_t{frame_count} * static_cast<AddPlugin*>(user_data)->channel_count;
        for (std::size_t sample = 0; sample < samples; ++sample) {
            frames[sample] += value;
        }
    }
    static void destroy(void* /*user_data*/, void* /*effect*/,
                        const rkau_plugin_memory* /*memory*/) {}

    void add_to(const MixContext& context) {
        const rkau_effect_desc desc{
            .struct_size = sizeof(rkau_effect_desc),
            .name = "add",
            .name_length = 3,
            .settings = settings.data(),
            .setting_count = 1,
            .user_data = this,
            .create = &AddPlugin::create,
            .process = &AddPlugin::process,
            .set_settings = nullptr,
            .destroy = &AddPlugin::destroy,
        };
        REQUIRE(rkau_effect_register(context.get(), &desc) == RKAU_OK);
    }
};

// The left channel of ramp.wav from frame `position` on, times `gain`.
std::vector<float> ramp_times(float gain, std::size_t frames, std::size_t position = 0) {
    std::vector<float> expected(frames);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        expected[frame] = ramp_at(position + frame) * gain;
    }
    return expected;
}

constexpr std::string_view step_on_sfx = "[events.step]\nsounds = ['ramp.wav']\nbus = 'sfx'\n";

} // namespace

TEST_CASE("an effect plug-in registers once by its name") {
    GainPlugin plugin;
    MixContext context;
    const rkau_effect_desc desc = plugin.desc();
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_OK);
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    const rkau_effect_desc other = plugin.desc("other_gain");
    CHECK(rkau_effect_register(context.get(), &other) == RKAU_OK);
}

TEST_CASE("an effect plug-in with a bad field does not register") {
    GainPlugin plugin;
    MixContext context;
    CHECK(rkau_effect_register(nullptr, nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    CHECK(rkau_effect_register(context.get(), nullptr) == RKAU_ERROR_INVALID_ARGUMENT);
    rkau_effect_desc desc = plugin.desc();
    CHECK(rkau_effect_register(nullptr, &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc.struct_size = 4;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_STRUCT_SIZE);
    desc = plugin.desc("");
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = plugin.desc(std::string_view("a_name_that_is_longer_than_sixty_four_bytes_"
                                        "and_so_is_not_a_good_name"));
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = plugin.desc();
    desc.create = nullptr;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = plugin.desc();
    desc.process = nullptr;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = plugin.desc();
    desc.destroy = nullptr;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = plugin.desc();
    desc.setting_count = RKAU_MAX_EFFECT_SETTINGS + 1;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    desc = plugin.desc();
    desc.settings = nullptr;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    // The plug-in did not register: a good desc with its name works.
    desc = plugin.desc();
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_OK);
}

TEST_CASE("an effect plug-in with a bad setting does not register") {
    GainPlugin plugin;
    MixContext context;
    const rkau_effect_desc desc = plugin.desc();
    const auto refused = [&](rkau_effect_setting setting) {
        plugin.settings[0] = setting;
        return rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT;
    };
    const rkau_effect_setting good{
        .name = "gain",
        .name_length = 4,
        .min_value = 0.0F,
        .max_value = 4.0F,
        .default_value = 1.0F,
    };
    rkau_effect_setting bad = good;
    bad.name_length = 0;
    CHECK(refused(bad));
    bad = good;
    bad.name = "type";
    CHECK(refused(bad));
    bad = good;
    bad.min_value = 5.0F;
    CHECK(refused(bad));
    bad = good;
    bad.default_value = 4.5F;
    CHECK(refused(bad));
    bad = good;
    bad.max_value = std::numeric_limits<float>::infinity();
    CHECK(refused(bad));
    bad = good;
    bad.min_value = std::numeric_limits<float>::quiet_NaN();
    CHECK(refused(bad));
    plugin.settings[0] = good;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_OK);
}

TEST_CASE("an effect plug-in cannot have two settings with one name") {
    GainPlugin plugin;
    MixContext context;
    std::array<rkau_effect_setting, 2> settings{
        {
            {
                .name = "gain",
                .name_length = 4,
                .min_value = 0.0F,
                .max_value = 1.0F,
                .default_value = 1.0F,
            },
            {
                .name = "gain",
                .name_length = 4,
                .min_value = 0.0F,
                .max_value = 1.0F,
                .default_value = 1.0F,
            },
        },
    };
    rkau_effect_desc desc = plugin.desc();
    desc.settings = settings.data();
    desc.setting_count = 2;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_ERROR_INVALID_ARGUMENT);
    settings[1].name = "mix";
    settings[1].name_length = 3;
    CHECK(rkau_effect_register(context.get(), &desc) == RKAU_OK);
}

TEST_CASE("a context takes at most 32 effect plug-ins") {
    GainPlugin plugin;
    MixContext context;
    std::array<std::array<char, 8>, RKAU_MAX_EFFECT_PLUGINS + 1> names{};
    for (std::size_t index = 0; index < names.size(); ++index) {
        names.at(index) = {
            'e',
            static_cast<char>('a' + (index / 26)),
            static_cast<char>('a' + (index % 26)),
        };
        const rkau_effect_desc desc = plugin.desc(std::string_view(names.at(index).data(), 3));
        const rkau_result expected =
            index < RKAU_MAX_EFFECT_PLUGINS ? RKAU_OK : RKAU_ERROR_POOL_FULL;
        CHECK(rkau_effect_register(context.get(), &desc) == expected);
    }
}

TEST_CASE("an effect plug-in on a bus changes its sound with the settings of the mix file") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\ngain = 0.5\n") ==
            RKAU_OK);
    REQUIRE(context.load_events(step_on_sfx) == RKAU_OK);
    CHECK(context.host.diagnostics.text().empty());
    CHECK(plugin.creates == 1);
    CHECK(plugin.sample_rate == 48000);
    CHECK(plugin.channel_count == 2);
    REQUIRE(context.play("step") != 0);
    context.update();
    CHECK(context.render_left(1000) == ramp_times(0.5F, 1000));
}

TEST_CASE("an effect plug-in gets the default of each setting that the mix file does not give") {
    GainPlugin plugin;
    MixContext context;
    plugin.settings[0].default_value = 0.25F;
    plugin.add_to(context);
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n") == RKAU_OK);
    CHECK(plugin.created_gains == std::vector<float>{0.25F});
}

TEST_CASE("the effect plug-ins of a bus play in file order before its volume and its sends") {
    GainPlugin gain;
    AddPlugin add;
    MixContext context;
    gain.add_to(context);
    add.add_to(context);
    // The sum: x * 0.5 + 0.25, then the volume of the bus halves it. The send
    // takes the same sound to the bus "copy", which sounds once more.
    REQUIRE(context.load_mix("[bus.sfx]\nvolume_db = -6.020599913\n"
                             "sends = { copy = -200 }\n"
                             "[[bus.sfx.effects]]\ntype = 'gain'\ngain = 0.5\n"
                             "[[bus.sfx.effects]]\ntype = 'add'\nvalue = 0.25\n"
                             "[bus.copy]\n") != RKAU_OK);
    REQUIRE(context.load_mix("[bus.sfx]\nvolume_db = -6.020599913\n"
                             "[bus.sfx.sends]\ncopy = 0\n"
                             "[[bus.sfx.effects]]\ntype = 'gain'\ngain = 0.5\n"
                             "[[bus.sfx.effects]]\ntype = 'add'\nvalue = 0.25\n"
                             "[bus.copy]\n") == RKAU_OK);
    REQUIRE(context.load_events(step_on_sfx) == RKAU_OK);
    REQUIRE(context.play("step") != 0);
    context.update();
    const std::vector<float> left = context.render_left(500);
    for (std::size_t frame = 0; frame < left.size(); ++frame) {
        const float sfx = ((ramp_at(frame) * 0.5F) + 0.25F) * 0.5F;
        CHECK(std::abs(left[frame] - (2.0F * sfx)) < 1e-6F);
    }
}

TEST_CASE("an effect plug-in on the master bus processes each block, also in silence") {
    AddPlugin add;
    MixContext context;
    add.add_to(context);
    REQUIRE(context.load_mix("[[bus.master.effects]]\ntype = 'add'\nvalue = 0.125\n") == RKAU_OK);
    context.update();
    CHECK(context.render_left(600) == std::vector<float>(600, 0.125F));
}

TEST_CASE("an effect plug-in on a silent bus processes each block, so that a tail plays") {
    AddPlugin add;
    MixContext context;
    add.add_to(context);
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'add'\nvalue = -0.5\n") ==
            RKAU_OK);
    context.update();
    CHECK(context.render_left(600) == std::vector<float>(600, -0.5F));
}

TEST_CASE("an unknown effect type and a bad setting are errors of the mix file") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'echo'\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ngain = 0.5\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 3\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\ngain = 4.5\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\ngain = -0.1\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\ngain = 'loud'\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_mix("[bus.sfx]\neffects = 3\n") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.load_mix("[bus.sfx]\neffects = [3]\n") == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() ==
          "error mix.toml:3:8 unknown effect type 'echo': no effect plug-in has this name\n"
          "error mix.toml:2:1 an effect must have a 'type': the name of an effect plug-in\n"
          "error mix.toml:3:8 an effect must have a 'type': the name of an effect plug-in\n"
          "error mix.toml:4:8 'gain' must be a number in the range of the effect 'gain'\n"
          "error mix.toml:4:8 'gain' must be a number in the range of the effect 'gain'\n"
          "error mix.toml:4:8 'gain' must be a number in the range of the effect 'gain'\n"
          "error mix.toml:2:11 'effects' must be a list of tables\n"
          "error mix.toml:2:12 'effects' must be a list of tables\n");
    CHECK(plugin.creates == 0);
}

TEST_CASE("an unknown key of an effect table is a warning") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\nwet = 1\n") == RKAU_OK);
    CHECK(context.host.diagnostics.text() == "warning mix.toml:4:1 unknown key 'wet'\n");
    CHECK(plugin.creates == 1);
}

TEST_CASE("a bus can have at most 8 effects") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    std::string mix = "[bus.sfx]\n";
    for (int effect = 0; effect < 9; ++effect) {
        mix += "[[bus.sfx.effects]]\ntype = 'gain'\n";
    }
    CHECK(context.load_mix(mix) == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() ==
          "error mix.toml:18:1 a bus can have at most 8 effects\n");
    mix.resize(mix.size() - std::string_view("[[bus.sfx.effects]]\ntype = 'gain'\n").size());
    CHECK(context.load_mix(mix) == RKAU_OK);
    CHECK(plugin.creates == 8);
}

TEST_CASE("each effect goes back to its plug-in and the plug-in memory to the host") {
    TestHost host;
    host.files.add("mix.toml", "[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n"
                               "[[bus.master.effects]]\ntype = 'gain'\n");
    GainPlugin plugin;
    {
        TestContext context(host);
        REQUIRE(context.ok());
        const rkau_effect_desc desc = plugin.desc();
        REQUIRE(rkau_effect_register(context.get(), &desc) == RKAU_OK);
        REQUIRE(rkau_mix_load(context.get(), "mix.toml", 8) == RKAU_OK);
        CHECK(plugin.creates == 2);
        CHECK(host.allocator.live_allocations(RKAU_MEMORY_TAG_PLUGIN) > 2);
    }
    CHECK(plugin.destroys == 2);
    CHECK(host.allocator.live_allocations() == 0);
    CHECK(host.allocator.errors() == 0);
}

TEST_CASE("a plug-in that does not make its effect fails the mix load and leaks nothing") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    const std::size_t live = context.host.allocator.live_allocations();
    const std::string mix = "[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n"
                            "[bus.voice]\n[[bus.voice.effects]]\ntype = 'gain'\n";
    // The first effect works; the second one fails.
    plugin.create_result = RKAU_ERROR_FILE_READ;
    CHECK(context.load_mix(mix) == RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() ==
          "error mix.toml:2:1 the effect plug-in 'gain' could not make the effect\n");
    plugin.create_result = RKAU_ERROR_OUT_OF_MEMORY;
    CHECK(context.load_mix(mix) == RKAU_ERROR_OUT_OF_MEMORY);
    CHECK(context.host.allocator.live_allocations() == live);
    plugin.create_result = RKAU_OK;
    CHECK(context.load_mix(mix) == RKAU_OK);
    CHECK(plugin.creates == 2);
    CHECK(plugin.destroys == 0);
}

TEST_CASE("a mix load that fails after effects were made gives them back") {
    GainPlugin plugin;
    MixContext context;
    // The plug-in makes the first effect and fails the second one.
    struct FailSecond {
        static rkau_result create(void* user_data, std::uint32_t rate, std::uint32_t channels,
                                  const float* settings, const rkau_plugin_memory* memory,
                                  void** out_effect) {
            if (static_cast<GainPlugin*>(user_data)->creates == 1) {
                return RKAU_ERROR_INVALID_ARGUMENT;
            }
            return GainPlugin::create(user_data, rate, channels, settings, memory, out_effect);
        }
    };
    rkau_effect_desc desc = plugin.desc();
    desc.create = &FailSecond::create;
    REQUIRE(rkau_effect_register(context.get(), &desc) == RKAU_OK);
    const std::size_t live = context.host.allocator.live_allocations();
    CHECK(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n"
                           "[bus.voice]\n[[bus.voice.effects]]\ntype = 'gain'\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(plugin.creates == 1);
    CHECK(plugin.destroys == 1);
    CHECK(context.host.allocator.live_allocations() == live);
}

TEST_CASE("an effect plug-in that asks for memory while it processes gets none and a warning") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n") == RKAU_OK);
    context.update();
    plugin.allocate_in_process = true;
    const std::size_t allocations = context.host.allocator.total_allocations();
    context.skip(512);
    CHECK(context.host.allocator.total_allocations() == allocations);
    CHECK(plugin.process_block == nullptr);
    CHECK(context.host.diagnostics.text().empty());
    context.update();
    CHECK(context.host.diagnostics.text() ==
          "warning :0:0 the effect plug-in 'gain' used its memory functions outside its "
          "create and destroy calls\n");
    // The warning comes once for each time.
    plugin.allocate_in_process = false;
    context.update();
    CHECK(context.host.diagnostics.text() ==
          "warning :0:0 the effect plug-in 'gain' used its memory functions outside its "
          "create and destroy calls\n");
}

TEST_CASE("an effect plug-in that gives back memory while it processes gets a warning") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n") == RKAU_OK);
    context.update();
    plugin.deallocate_in_process = true;
    const std::size_t live = context.host.allocator.live_allocations();
    context.skip(512);
    plugin.deallocate_in_process = false;
    context.update();
    CHECK(context.host.allocator.live_allocations() == live);
    CHECK(context.host.allocator.errors() == 0);
    CHECK(context.host.diagnostics.text() ==
          "warning :0:0 the effect plug-in 'gain' used its memory functions outside its "
          "create and destroy calls\n");
}

TEST_CASE("the memory functions give no block for an alignment that is not a power of two") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n") == RKAU_OK);
    CHECK(plugin.creates == 1);
    CHECK(plugin.odd_alignment_block == nullptr);
}

TEST_CASE("the callbacks of an effect plug-in cannot load, play, update or destroy") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    context.host.files.add("mix2.toml", "[bus.other]\n");
    context.host.files.add("events2.toml", "[events.other]\n");
    REQUIRE(context.load_events(step_on_sfx) == RKAU_OK);
    plugin.reenter = context.get();
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\n") == RKAU_OK);
    CHECK(plugin.reentry_results == std::vector<rkau_result>(7, RKAU_ERROR_INVALID_ARGUMENT));
}

namespace {

constexpr std::string_view gain_mix = "[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\ngain = 0.5\n";

// Plays the ramp through the gain effect of `mix`, then renders a block so
// that the audio thread takes the graph.
void start_ramp(MixContext& context, std::string_view mix) {
    REQUIRE(context.load_mix(mix) == RKAU_OK);
    REQUIRE(context.load_events(step_on_sfx) == RKAU_OK);
    REQUIRE(context.play("step") != 0);
    context.update();
    CHECK(context.render_left(256) == ramp_times(0.5F, 256));
}

// Lets the audio thread take the graph of a reload and end the fade from the
// old graph, and the game thread get the old one back.
void settle(MixContext& context) {
    for (int block = 0; block < 4; ++block) {
        context.update();
        context.skip(1024);
    }
    context.update();
}

} // namespace

TEST_CASE("a hot reload gives new settings to the same effect when the plug-in can take them") {
    GainPlugin plugin;
    MixContext context;
    plugin.settable = true;
    plugin.add_to(context);
    start_ramp(context, gain_mix);
    REQUIRE(change_file(context, "mix.toml",
                        "[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\ngain = 2\n") == RKAU_OK);
    context.update();
    CHECK(context.render_left(256) == ramp_times(2.0F, 256, 256));
    settle(context);
    CHECK(plugin.creates == 1);
    CHECK(plugin.destroys == 0);
    CHECK(plugin.set_gains == std::vector<float>{2.0F});
}

TEST_CASE("a hot reload with the same settings keeps the effect and calls no plug-in function") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    start_ramp(context, gain_mix);
    REQUIRE(change_file(context, "mix.toml", std::string(gain_mix) + "[bus.voice]\n") == RKAU_OK);
    settle(context);
    CHECK(plugin.creates == 1);
    CHECK(plugin.destroys == 0);
    CHECK(plugin.set_gains.empty());
}

TEST_CASE("a hot reload makes a new effect when the plug-in cannot take new settings") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    start_ramp(context, gain_mix);
    REQUIRE(change_file(context, "mix.toml",
                        "[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'gain'\ngain = 2\n") == RKAU_OK);
    settle(context);
    CHECK(plugin.creates == 2);
    CHECK((plugin.created_gains == std::vector<float>{0.5F, 2.0F}));
    CHECK(plugin.destroys == 1);
    CHECK(plugin.set_gains.empty());
}

TEST_CASE("a hot reload makes a new effect when the type at its place changes") {
    GainPlugin plugin;
    AddPlugin add;
    MixContext context;
    plugin.settable = true;
    plugin.add_to(context);
    add.add_to(context);
    start_ramp(context, gain_mix);
    REQUIRE(change_file(context, "mix.toml",
                        "[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'add'\n"
                        "[[bus.sfx.effects]]\ntype = 'gain'\ngain = 0.5\n") == RKAU_OK);
    settle(context);
    CHECK(plugin.creates == 2);
    CHECK(plugin.destroys == 1);
    CHECK(plugin.set_gains.empty());
}

TEST_CASE("rendering with effect plug-ins asks for no memory") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    start_ramp(context, gain_mix);
    std::vector<float> output(std::size_t{512} * 2);
    const std::size_t host_before = context.host.allocator.total_allocations();
    const std::size_t new_before = rakit::test::global_new_calls();
    for (int block = 0; block < 50; ++block) {
        rkau_context_render(context.get(), output.data(), 512);
    }
    CHECK(context.host.allocator.total_allocations() == host_before);
    CHECK(rakit::test::global_new_calls() == new_before);
}

TEST_CASE("the allocation check of the tests sees a plug-in that uses operator new to process") {
    AddPlugin add;
    MixContext context;
    add.add_to(context);
    struct Leaky {
        static void process(void* /*user_data*/, void* /*effect*/, float* /*frames*/,
                            std::uint32_t /*frame_count*/) {
            // Through a volatile pointer, so that the optimizer cannot
            // remove the pair of calls.
            static const int* volatile kept = nullptr;
            kept = new int(0);
            delete kept;
        }
        static rkau_result create(void* /*user_data*/, std::uint32_t /*sample_rate*/,
                                  std::uint32_t /*channel_count*/, const float* /*settings*/,
                                  const rkau_plugin_memory* /*memory*/, void** out_effect) {
            *out_effect = nullptr;
            return RKAU_OK;
        }
    };
    const rkau_effect_desc desc{
        .struct_size = sizeof(rkau_effect_desc),
        .name = "leaky",
        .name_length = 5,
        .settings = nullptr,
        .setting_count = 0,
        .user_data = &add,
        .create = &Leaky::create,
        .process = &Leaky::process,
        .set_settings = nullptr,
        .destroy = &AddPlugin::destroy,
    };
    REQUIRE(rkau_effect_register(context.get(), &desc) == RKAU_OK);
    REQUIRE(context.load_mix("[bus.sfx]\n[[bus.sfx.effects]]\ntype = 'leaky'\n") == RKAU_OK);
    context.update();
    std::vector<float> output(std::size_t{512} * 2);
    const std::size_t new_before = rakit::test::global_new_calls();
    rkau_context_render(context.get(), output.data(), 512);
    CHECK(rakit::test::global_new_calls() > new_before);
}

TEST_CASE("a snapshot cannot change the effects of a bus") {
    GainPlugin plugin;
    MixContext context;
    plugin.add_to(context);
    CHECK(context.load_mix("[bus.sfx]\n[snapshot.quiet.bus.sfx]\neffects = []\n") ==
          RKAU_ERROR_INVALID_FILE);
    CHECK(context.host.diagnostics.text() ==
          "error mix.toml:3:1 a snapshot cannot change 'effects'\n");
}
