#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/error.hpp"
#include "core/panner.hpp"

#include <cmath>
#include <expected>
#include <initializer_list>
#include <optional>

using rakit::audio::Error;
using rakit::audio::Listener;
using rakit::audio::Orientation;
using rakit::audio::SourcePlace;
using rakit::audio::Vector3;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_result;

namespace {

// A vector of the C API as a vector of the core, or nothing when a value is
// not finite.
std::optional<Vector3> vector_of(const rkau_vector3& vector) noexcept {
    for (const float value : {vector.x, vector.y, vector.z}) {
        if (!std::isfinite(value)) {
            return std::nullopt;
        }
    }
    return Vector3{
        .x = static_cast<double>(vector.x),
        .y = static_cast<double>(vector.y),
        .z = static_cast<double>(vector.z),
    };
}

} // namespace

extern "C" rkau_result rkau_listener_set(rkau_context* context, const rkau_listener* listener) {
    if (context == nullptr || listener == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (listener->struct_size != sizeof(rkau_listener)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    const std::optional<Vector3> position = vector_of(listener->position);
    const std::optional<Vector3> forward = vector_of(listener->forward);
    const std::optional<Vector3> upward = vector_of(listener->up);
    const std::optional<Vector3> velocity = vector_of(listener->velocity);
    if (!position || !forward || !upward || !velocity) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::optional<Orientation> orientation =
        rakit::audio::make_orientation(*forward, *upward);
    if (!orientation) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> set = from_handle(context)->set_listener(
        Listener{.position = *position, .orientation = *orientation, .velocity = *velocity});
    return set ? RKAU_OK : to_result(set.error());
}

extern "C" rkau_result rkau_instance_set_position(rkau_context* context, rkau_instance instance,
                                                  const rkau_instance_position* position) {
    if (context == nullptr || position == nullptr) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    if (position->struct_size != sizeof(rkau_instance_position)) {
        return RKAU_ERROR_INVALID_STRUCT_SIZE;
    }
    const std::optional<Vector3> place = vector_of(position->position);
    const std::optional<Vector3> velocity = vector_of(position->velocity);
    const std::optional<Vector3> forward = vector_of(position->forward);
    if (!place || !velocity || !forward) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<void, Error> set = from_handle(context)->set_instance_place(
        instance, SourcePlace{.position = *place, .velocity = *velocity, .forward = *forward});
    return set ? RKAU_OK : to_result(set.error());
}
