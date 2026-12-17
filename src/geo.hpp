#pragma once
#include "vision.hpp"
#include <cstddef>
#include <optional>
namespace heritage {
struct Coord { double lat, lon; }; // decimal degrees, north/east positive
struct Place {
    int id;
    std::string name, type, city;
    std::optional<Coord> coord;
};
struct Nearby {
    int id;
    double km; // -1 only for non-geographic related places
    double score;
    std::string reason;
};
// EXIF is optional. Read in the caller's process without persisting any GPS tags.
std::optional<Coord> gps(const Path& file);
bool valid(Coord c);
double distanceKm(Coord a, Coord b);
// Inclusive straight-line radius. Preserve both archive cards for image matching.
std::vector<Nearby> nearby(const std::vector<Place>& places, Coord center, double radiusKm);
// Deduplicates aliases. Unknown origin falls back to clearly labelled type matches.
std::vector<Nearby> recommend(const std::vector<Place>& places, int id, double radiusKm, std::size_t limit);
} // namespace heritage
