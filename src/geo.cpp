#include "geo.hpp"
#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
#include <libexif/exif-data.h>
#include <libexif/exif-utils.h>
#include <memory>
#endif
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <unordered_set>

namespace heritage {
namespace {
#ifdef _WIN32
using Microsoft::WRL::ComPtr;
struct ComScope {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
};
struct MetadataValue {
    PROPVARIANT value{};
    ~MetadataValue() { PropVariantClear(&value); }
};
std::optional<double> angle(IWICMetadataQueryReader* reader, const wchar_t* refPath,
                            const wchar_t* positionPath, char positive, char negative) {
    MetadataValue ref, dms;
    if (FAILED(reader->GetMetadataByName(refPath, &ref.value)) ||
        FAILED(reader->GetMetadataByName(positionPath, &dms.value))) return {};
    if (ref.value.vt != VT_LPSTR || !ref.value.pszVal || !ref.value.pszVal[0] || ref.value.pszVal[1]) return {};
    const char side = ref.value.pszVal[0];
    if (side != positive && side != negative) return {};
    if (dms.value.vt != (VT_VECTOR | VT_UI8) || dms.value.cauh.cElems != 3 || !dms.value.cauh.pElems) return {};
    double parts[3];
    for (int i = 0; i < 3; ++i) {
        // WIC exposes each unsigned TIFF RATIONAL in numerator / denominator order.
        const auto r = dms.value.cauh.pElems[i];
        if (!r.HighPart) return {};
        parts[i] = double(r.LowPart) / r.HighPart;
    }
    if (parts[1] >= 60 || parts[2] >= 60) return {};
    double result = parts[0] + parts[1]/60.0 + parts[2]/3600.0;
    return side == negative ? -result : result;
}
#else
std::optional<double> angle(ExifData* data, unsigned refTag, unsigned positionTag,
                            char positive, char negative) {
    auto* gps = data->ifd[EXIF_IFD_GPS];
    if (!gps) return {};
    auto* ref = exif_content_get_entry(gps, static_cast<ExifTag>(refTag));
    auto* dms = exif_content_get_entry(gps, static_cast<ExifTag>(positionTag));
    if (!ref || !ref->data || ref->format != EXIF_FORMAT_ASCII || ref->size < 2 ||
        ref->data[1] != 0 || !dms || !dms->data || dms->format != EXIF_FORMAT_RATIONAL ||
        dms->components != 3 || dms->size < 24) return {};
    const auto side = ref->data[0];
    if (side != positive && side != negative) return {};
    const auto order = exif_data_get_byte_order(data);
    double parts[3];
    for (int i=0; i<3; ++i) {
        const auto r = exif_get_rational(dms->data + 8*i, order);
        if (!r.denominator) return {};
        parts[i] = double(r.numerator) / r.denominator;
    }
    if (parts[1] >= 60 || parts[2] >= 60) return {};
    const auto result = parts[0] + parts[1]/60.0 + parts[2]/3600.0;
    return side == negative ? -result : result;
}
#endif
void checkRadius(double r) {
    if (!std::isfinite(r) || r < 0.) throw std::invalid_argument("半径必须为非负有限数，单位为公里");
}
bool hasLocation(const Place& p) { return p.coord && valid(*p.coord); }
// Aliases recorded in the original demo archive. A separate import may assign
// these numbers to unrelated places. Check both the original name and the id.
int groupId(const Place& p) {
    if ((p.id == 5 && p.name == "三元阁") || (p.id == 6 && p.name == "广储门")) return -1;
    return p.id;
}
} // namespace

std::optional<Coord> gps(const Path& file) {
    std::error_code ec;
    const auto bytes = std::filesystem::file_size(file,ec);
    if (ec || !bytes || bytes > 64ull*1024*1024) return {};
#ifdef _WIN32
    ComScope com;
    if (FAILED(com.hr) && com.hr != RPC_E_CHANGED_MODE) return {};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICMetadataQueryReader> reader;
    GUID format{};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(file.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder)) ||
        FAILED(decoder->GetContainerFormat(&format)) || !IsEqualGUID(format,GUID_ContainerFormatJpeg) ||
        FAILED(decoder->GetFrame(0,&frame)) || FAILED(frame->GetMetadataQueryReader(&reader))) return {};
    auto lat = angle(reader.Get(),L"/app1/ifd/gps/{ushort=1}",L"/app1/ifd/gps/{ushort=2}",'N','S');
    auto lon = angle(reader.Get(),L"/app1/ifd/gps/{ushort=3}",L"/app1/ifd/gps/{ushort=4}",'E','W');
#else
    std::unique_ptr<ExifData,decltype(&exif_data_unref)> data(
        exif_data_new_from_file(file.c_str()),exif_data_unref);
    if (!data) return {};
    auto lat = angle(data.get(),EXIF_TAG_GPS_LATITUDE_REF,EXIF_TAG_GPS_LATITUDE,'N','S');
    auto lon = angle(data.get(),EXIF_TAG_GPS_LONGITUDE_REF,EXIF_TAG_GPS_LONGITUDE,'E','W');
#endif
    if (!lat || !lon || !valid({*lat,*lon})) return {};
    return Coord{*lat,*lon};
}

bool valid(Coord c) {
    return std::isfinite(c.lat) && std::isfinite(c.lon) && std::abs(c.lat) <= 90 && std::abs(c.lon) <= 180;
}

double distanceKm(Coord a, Coord b) {
    if (!valid(a) || !valid(b)) throw std::invalid_argument("纬度须在 -90 到 90，经度须在 -180 到 180");
    constexpr double rad = std::numbers::pi / 180.0;
    constexpr double earthKm = 6371.0088;
    double x = std::sin((b.lat-a.lat)*rad/2);
    double y = std::sin(std::remainder(b.lon-a.lon,360.)*rad/2);
    const double latCos = (std::abs(a.lat)==90. || std::abs(b.lat)==90.) ?
        0. : std::cos(a.lat*rad)*std::cos(b.lat*rad);
    const double h = std::clamp(x*x + latCos*y*y, 0., 1.);
    return 2.*earthKm*std::atan2(std::sqrt(h),std::sqrt(1.-h));
}

std::vector<Nearby> nearby(const std::vector<Place>& places, Coord center, double radiusKm) {
    checkRadius(radiusKm);
    if (!valid(center)) throw std::invalid_argument("中心点坐标无效");
    std::vector<Nearby> result;
    for (const auto& p : places) {
        if (!hasLocation(p)) continue;
        double km = distanceKm(center,*p.coord);
        if (km <= radiusKm) result.push_back({p.id,km,1.0/(1.0+km),"距指定位置的直线距离"});
    }
    std::sort(result.begin(),result.end(),[](const Nearby& a,const Nearby& b) {
        return a.km == b.km ? a.id < b.id : a.km < b.km;
    });
    return result;
}

std::vector<Nearby> recommend(const std::vector<Place>& places, int id, double radiusKm, std::size_t limit) {
    checkRadius(radiusKm);
    auto ref = std::find_if(places.begin(),places.end(),[id](const Place& p){return p.id==id;});
    if (ref == places.end() || !limit) return {};
    const bool located = hasLocation(*ref);
    struct Match { int group; Nearby item; };
    std::vector<Match> matches;
    for (const auto& p : places) {
        const int group = groupId(p);
        if (p.id == id || group == groupId(*ref)) continue;
        const bool sameCity = !ref->city.empty() && ref->city==p.city;
        const bool sameType = !ref->type.empty() && ref->type==p.type;
        if (!located) {
            if (sameType) matches.push_back({group,{p.id,-1.,sameCity?1.:.75,"同类建筑，原档案缺少坐标，无法判断远近"}});
            continue;
        }
        if (!hasLocation(p)) continue;
        double km = distanceKm(*ref->coord,*p.coord);
        if (km > radiusKm) continue;
        // Favor proximity on a walking scale, with bounded city and type boosts.
        double score = .65/(1.+km) + (sameType?.22:0.) + (sameCity?.13:0.);
        std::string reason = sameCity ? "同城" : "周边";
        reason += sameType ? "同类建筑" : "文化地标";
        matches.push_back({group,{p.id,km,score,std::move(reason)}});
    }
    std::sort(matches.begin(),matches.end(),[](const Match& a,const Match& b) {
        if (a.item.score!=b.item.score) return a.item.score>b.item.score;
        if (a.item.km!=b.item.km) return a.item.km<b.item.km;
        return a.item.id<b.item.id;
    });
    std::unordered_set<int> seen;
    std::vector<Nearby> result;
    for (auto& m : matches) {
        if (!seen.insert(m.group).second) continue;
        result.push_back(std::move(m.item));
        if (result.size() == limit) break;
    }
    return result;
}
} // namespace heritage
