#include "data/music_reader.hpp"

#include "core/diagnostics.hpp"
#include "core/error.hpp"
#include "core/event_settings.hpp"
#include "core/music_settings.hpp"
#include "data/reader_support.hpp"
#include "data/sound_keys.hpp"
#include "data/toml.hpp"

#include <cstdint>
#include <expected>
#include <string_view>

namespace rakit::audio::data {
namespace {

// Gives the error "the WHAT 'NAME' TEXT" for the table `table`.
void table_error(const TomlValue& table, SourcePosition position, std::string_view what,
                 std::string_view text, Reporter& reporter) noexcept {
    reporter.error(position, MessageBuilder()
                                 .append("the ")
                                 .append(what)
                                 .append(" '")
                                 .append(table.key)
                                 .append("' ")
                                 .append(text));
}

// Reads a whole number from 1 to `highest` into `out`.
void read_count(const TomlValue& value, std::uint32_t highest, std::string_view range_text,
                std::uint32_t& out, Reporter& reporter) noexcept {
    std::uint32_t number = 0;
    if (!read_whole_number(value, highest, range_text, number, reporter)) {
        return;
    }
    if (number == 0) {
        reporter.error(value.position, MessageBuilder()
                                           .append("'")
                                           .append(value.key)
                                           .append("' must be a whole number from ")
                                           .append(range_text));
        return;
    }
    out = number;
}

// Reads a key of the tempo. Gives false for another key.
bool read_tempo(const TomlValue& key, double& bpm, std::uint32_t& beats_per_bar,
                Reporter& reporter) noexcept {
    if (key.key == "bpm") {
        read_number(key, min_bpm, max_bpm, "20 to 400", bpm, reporter);
    } else if (key.key == "beats_per_bar") {
        read_count(key, max_beats_per_bar, "1 to 16", beats_per_bar, reporter);
    } else {
        return false;
    }
    return true;
}

void read_layer(const TomlValue& table, LayerDefinition& layer, Reporter& reporter) noexcept {
    bool has_sound = false;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "sound") {
            has_sound = true;
            if (key->type != TomlType::string || key->string.empty()) {
                reporter.error(key->position,
                               MessageBuilder().append("'sound' must be the path of a sound file"));
            } else {
                layer.sound = SoundDefinition{.path = key->string, .position = key->position};
            }
        } else if (key->key == "volume_db") {
            read_number(*key, min_volume_db, max_volume_db, "-96 to 24", layer.volume_db, reporter);
        } else {
            reporter.unknown_key(*key);
        }
    }
    if (!has_sound) {
        reporter.error(table.position, MessageBuilder().append("a layer needs 'sound'"));
    }
}

std::expected<void, Error> read_layers(const TomlValue& list, SectionDefinition& section,
                                       MusicDefinitions& out, Reporter& reporter) noexcept {
    if (list.type != TomlType::array || list.first_child == nullptr) {
        reporter.error(list.position,
                       MessageBuilder().append("'layers' must be a list of one or more tables"));
        return {};
    }
    section.first_layer = static_cast<std::uint32_t>(out.layers.size());
    for (const TomlValue* item = list.first_child; item != nullptr; item = item->next) {
        if (item->type != TomlType::table) {
            reporter.error(item->position, MessageBuilder().append("a layer must be a table"));
            continue;
        }
        if (section.layer_count == max_section_layers) {
            reporter.error(item->position,
                           MessageBuilder().append("a section can have at most 8 layers"));
            return {};
        }
        LayerDefinition layer;
        read_layer(*item, layer, reporter);
        if (const std::expected<void, Error> added = out.layers.push_back(layer); !added) {
            return added;
        }
        ++section.layer_count;
    }
    return {};
}

// Reads one [music.PIECE.sections.NAME] table into `section`, which has the
// tempo of the piece: 0 beats per minute when the piece gives none.
std::expected<void, Error> read_section(const TomlValue& table, SectionDefinition& section,
                                        MusicDefinitions& out, Reporter& reporter) noexcept {
    section.name = table.key;
    section.position = table.key_position;
    if (table.key.empty()) {
        reporter.error(table.key_position,
                       MessageBuilder().append("a section name cannot be empty"));
    }
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "bars") {
            read_count(*key, max_section_bars, "1 to 1024", section.bars, reporter);
        } else if (key->key == "layers") {
            if (const std::expected<void, Error> read = read_layers(*key, section, out, reporter);
                !read) {
                return read;
            }
        } else if (!read_tempo(*key, section.bpm, section.beats_per_bar, reporter)) {
            reporter.unknown_key(*key);
        }
    }
    if (table.find("bars") == nullptr) {
        table_error(table, table.key_position, "section", "needs 'bars'", reporter);
    }
    if (table.find("layers") == nullptr) {
        table_error(table, table.key_position, "section", "needs 'layers'", reporter);
    }
    if (section.bars > 0 && section.bpm > 0.0 &&
        seconds_of_bars(section.bars, section.beats_per_bar, section.bpm) < min_section_seconds) {
        table_error(table, table.key_position, "section", "must take 0.25 seconds or more",
                    reporter);
    }
    return {};
}

std::expected<void, Error> read_sections(const TomlValue& table, PieceDefinition& piece,
                                         MusicDefinitions& out, Reporter& reporter) noexcept {
    if (table.type != TomlType::table || table.first_child == nullptr) {
        reporter.error(table.position,
                       MessageBuilder().append("'sections' must have one or more tables"));
        return {};
    }
    piece.first_section = static_cast<std::uint32_t>(out.sections.size());
    for (const TomlValue* item = table.first_child; item != nullptr; item = item->next) {
        if (item->type != TomlType::table) {
            table_error(*item, item->position, "section", "must be a table", reporter);
            continue;
        }
        if (piece.section_count == max_music_sections) {
            reporter.error(
                item->key_position,
                MessageBuilder().append("a piece of music can have at most 32 sections"));
            return {};
        }
        SectionDefinition section{
            .name = {},
            .beats_per_bar = piece.beats_per_bar,
            .bpm = piece.bpm,
        };
        if (const std::expected<void, Error> read = read_section(*item, section, out, reporter);
            !read) {
            return read;
        }
        if (const std::expected<void, Error> added = out.sections.push_back(section); !added) {
            return added;
        }
        ++piece.section_count;
    }
    return {};
}

// Reads one [music.NAME] table into `piece`.
std::expected<void, Error> read_piece(const TomlValue& table, PieceDefinition& piece,
                                      MusicDefinitions& out, Reporter& reporter) noexcept {
    constexpr std::string_view what = "piece of music";
    piece.name = table.key;
    piece.position = table.key_position;
    if (table.key.empty()) {
        reporter.error(table.key_position,
                       MessageBuilder().append("the name of a piece of music cannot be empty"));
    }
    const TomlValue* sections = nullptr;
    for (const TomlValue* key = table.first_child; key != nullptr; key = key->next) {
        if (key->key == "sections") {
            sections = key;
        } else if (key->key == "bus") {
            read_bus(*key, "music", piece.bus, piece.bus_position, reporter);
        } else if (key->key == "load") {
            read_load(*key, piece.load, reporter);
        } else if (key->key == "volume_db") {
            read_number(*key, min_volume_db, max_volume_db, "-96 to 24", piece.volume_db, reporter);
        } else if (!read_tempo(*key, piece.bpm, piece.beats_per_bar, reporter)) {
            reporter.unknown_key(*key);
        }
    }
    if (table.find("bpm") == nullptr) {
        table_error(table, table.key_position, what, "needs 'bpm'", reporter);
    }
    if (sections == nullptr) {
        table_error(table, table.key_position, what, "needs 'sections'", reporter);
        return {};
    }
    // The sections use the tempo of the piece, which can come later in the
    // table.
    return read_sections(*sections, piece, out, reporter);
}

} // namespace

std::expected<void, Error> read_music(const TomlValue& table, MusicDefinitions& out,
                                      Reporter& reporter) noexcept {
    if (table.type != TomlType::table) {
        reporter.error(table.position, MessageBuilder().append("'music' must be a table"));
        return {};
    }
    for (const TomlValue* item = table.first_child; item != nullptr; item = item->next) {
        if (item->type != TomlType::table) {
            table_error(*item, item->position, "piece of music", "must be a table", reporter);
            continue;
        }
        PieceDefinition piece;
        if (const std::expected<void, Error> read = read_piece(*item, piece, out, reporter);
            !read) {
            return read;
        }
        if (const std::expected<void, Error> added = out.pieces.push_back(piece); !added) {
            return added;
        }
    }
    return {};
}

} // namespace rakit::audio::data
