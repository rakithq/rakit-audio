// Tests of files that play by their path, with no event file, through the C
// API: WAV files and the files of a decoder plug-in.
#include "file_context.hpp"
#include "mix_context.hpp"
#include "rakit_audio.h"
#include "rakit_test.hpp"

#include <cstddef>
#include <vector>

using rakit::test::count_differences;
using rakit::test::file_desc;
using rakit::test::FileContext;
using rakit::test::ramp_at;
using rakit::test::ramp_wav;

namespace {

// The left channel of ramp.wav from frame `first` on, and silence after its
// end.
std::vector<float> ramp(std::size_t first, std::size_t frames, std::size_t file_frames) {
    std::vector<float> samples(frames);
    for (std::size_t frame = 0; frame < frames && first + frame < file_frames; ++frame) {
        samples[frame] = ramp_at(first + frame);
    }
    return samples;
}

} // namespace

TEST_CASE("file play: a path alone gives a stream on the master bus at full volume") {
    FileContext files;
    files.add("ramp.wav", ramp_wav(1000));
    const rkau_instance instance = files.play(file_desc("ramp.wav"));
    CHECK(files.state(instance) == RKAU_INSTANCE_STATE_PLAYING);
    files.update();
    CHECK(files.host.files.loads("ramp.wav") == 0);
    CHECK(files.host.streams.open_streams() == 1);
    CHECK(count_differences(files.render_left(1200), ramp(0, 1200, 1000), 0.0F) == 0);
    files.update();
    CHECK(files.state(instance) == RKAU_INSTANCE_STATE_ENDED);
    CHECK(files.ended() == std::vector<rkau_instance>{instance});
    CHECK(files.host.diagnostics.text().empty());
}
