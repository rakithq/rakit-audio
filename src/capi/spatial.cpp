#include "rakit_audio.h"

#include "capi/capi.hpp"
#include "core/error.hpp"
#include "core/panner.hpp"

#include <expected>

using rakit::audio::Error;
using rakit::audio::Listener;
using rakit::audio::Orientation;
using rakit::audio::SourcePlace;
using rakit::audio::Vector3;
using rakit::audio::capi::from_handle;
using rakit::audio::capi::to_result;

namespace {

// A vector of the C API as a vector of the core.
Vector3 vector_of(const rkau_vector3& vector) noexcept {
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
    const Vector3 position = vector_of(listener->position);
    const Vector3 velocity = vector_of(listener->velocity);
    if (!rakit::audio::is_finite(position) || !rakit::audio::is_finite(velocity)) {
        return RKAU_ERROR_INVALID_ARGUMENT;
    }
    const std::expected<Orientation, Error> orientation =
        rakit::audio::make_orientation(vector_of(listener->forward), vector_of(listener->up));
    if (!orientation) {
        return to_result(orientation.error());
    }
    const std::expected<void, Error> set = from_handle(context)->set_listener(
        Listener{.position = position, .orientation = *orientation, .velocity = velocity});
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
    // The core checks the handle first, then the values, as for a game
    // parameter.
    const std::expected<void, Error> set = from_handle(context)->set_instance_place(
        instance, SourcePlace{
                      .position = vector_of(position->position),
                      .velocity = vector_of(position->velocity),
                      .forward = vector_of(position->forward),
                  });
    return set ? RKAU_OK : to_result(set.error());
}
