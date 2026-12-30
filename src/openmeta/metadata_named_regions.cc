// SPDX-License-Identifier: Apache-2.0

#include "metadata_named_xmp_internal.h"
#include "metadata_ratio_internal.h"

#include <algorithm>
#include <charconv>
#include <limits>

namespace openmeta::detail {
namespace {

    using Status = MetadataNamedStatus;
    using View   = std::string_view;
    using Fields = std::span<const MetadataAssignment>;
    using capture::ExactRatio;

    constexpr uint32_t kMissing = kInvalidMetadataCreationFieldIndex;
    constexpr View kIptc        = "XMP-iptcExt:ImageRegion[";
    constexpr View kMwg         = "XMP-mwg-rs:Regions/";
    constexpr View kVertices    = "RegionBoundary/rbVertices[";

    struct Region final {
        uint32_t first        = kMissing;
        uint32_t id           = kMissing;
        uint32_t shape        = kMissing;
        uint32_t unit         = kMissing;
        uint32_t x            = kMissing;
        uint32_t y            = kMissing;
        uint32_t width        = kMissing;
        uint32_t height       = kMissing;
        uint32_t radius       = kMissing;
        uint32_t first_vertex = kMissing;
    };

    struct Point final {
        uint32_t region = 0U;
        uint32_t vertex = 0U;
        uint32_t x      = kMissing;
        uint32_t y      = kMissing;
    };

    static uint32_t take_index(View* path) noexcept
    {
        const size_t end = path->find("]/");
        if (end == View::npos)
            return 0U;
        uint32_t index    = 0U;
        const char* stop  = path->data() + end;
        const auto result = std::from_chars(path->data(), stop, index);
        path->remove_prefix(end + 2U);
        return result.ec == std::errc {} && result.ptr == stop ? index : 0U;
    }

    static Status number(View text, ExactRatio* value) noexcept
    {
        // Keep the unreduced power of ten for exact decimal edge comparisons.
        if (text.find('/') != View::npos)
            return Status::InvalidValue;
        const auto status = capture::parse_exact_ratio(text, false, value,
                                                       false);
        if (status == capture::NumericParseStatus::Invalid)
            return Status::InvalidValue;
        if (status != capture::NumericParseStatus::Ok)
            return Status::OutOfRange;
        const uint64_t whole = value->numerator / value->denominator;
        if (whole > UINT32_MAX
            || (whole == UINT32_MAX && value->numerator % value->denominator))
            return Status::OutOfRange;
        return Status::Ok;
    }

    static uint64_t fraction(const ExactRatio& input, uint64_t scale) noexcept
    {
        return (input.numerator % input.denominator)
               * (scale / input.denominator);
    }

    static MetadataNamedResult axis(Fields fields, uint32_t position,
                                    uint32_t extent, bool relative,
                                    bool centered,
                                    NamedRegionDimension* limit) noexcept
    {
        ExactRatio x, size;
        Status status = number(fields[position].value, &x);
        if (status != Status::Ok)
            return { status, position };
        if (relative && x.numerator > x.denominator)
            return { Status::OutOfRange, position };
        if (extent != kMissing) {
            status = number(fields[extent].value, &size);
            if (status != Status::Ok)
                return { status, extent };
            if (!size.numerator
                || (relative && size.numerator > size.denominator))
                return { Status::OutOfRange, extent };
        }
        const uint64_t scale = std::max(x.denominator, size.denominator);
        if (centered) {
            // MWG uses a normalized centre. Twice the nearer edge distance
            // cannot exceed the common denominator, including at 19 places.
            const uint64_t center = x.numerator * (scale / x.denominator);
            const uint64_t span   = size.numerator * (scale / size.denominator);
            if (span > 2U * std::min(center, scale - center))
                return { Status::OutOfRange, extent };
            return {};
        }

        // IPTC rectangles start at the top left. Test ceil(x+size) without
        // multiplying a pixel coordinate by the full common denominator.
        const uint64_t a = fraction(x, scale), b = fraction(size, scale);
        const uint64_t edge = x.numerator / x.denominator
                              + size.numerator / size.denominator
                              + (a || b ? 1U : 0U) + (a > scale - b ? 1U : 0U);
        const uint32_t owner = extent == kMissing ? position : extent;
        if (edge > (relative ? 1U : UINT32_MAX))
            return { Status::OutOfRange, owner };
        if (!relative && (limit->field == kMissing || edge > limit->pixels))
            *limit = { static_cast<uint32_t>(edge), owner };
        return {};
    }

    static MetadataNamedResult validate_iptc(Fields fields, const Region& r,
                                             NamedRegionBounds* bounds) noexcept
    {
        if (r.shape == kMissing || r.unit == kMissing)
            return { Status::InvalidValue, r.first };
        const View shape    = fields[r.shape].value;
        const View unit     = fields[r.unit].value;
        const bool relative = unit == "relative";
        if (!relative && unit != "pixel")
            return { Status::InvalidValue, r.unit };
        if (shape == "polygon") {
            if (r.first_vertex == kMissing)
                return { Status::InvalidValue, r.shape };
            for (uint32_t field : { r.x, r.y, r.width, r.height, r.radius })
                if (field != kMissing)
                    return { Status::Conflict, field };
            return {};
        }
        if (shape != "rectangle" && shape != "circle")
            return { Status::InvalidValue, r.shape };
        if (r.first_vertex != kMissing)
            return { Status::Conflict, r.first_vertex };
        if (r.x == kMissing || r.y == kMissing)
            return { Status::InvalidValue, r.shape };
        if (shape == "rectangle") {
            if (r.radius != kMissing)
                return { Status::Conflict, r.radius };
            if (r.width == kMissing || r.height == kMissing)
                return { Status::InvalidValue, r.shape };
        } else {
            if (r.width != kMissing || r.height != kMissing)
                return { Status::Conflict, std::min(r.width, r.height) };
            if (r.radius == kMissing)
                return { Status::InvalidValue, r.shape };
            // A circular radius is measured along the x axis, even on a
            // non-square canvas. The centre and radius have separate limits.
            ExactRatio radius;
            const Status status = number(fields[r.radius].value, &radius);
            if (status != Status::Ok)
                return { status, r.radius };
            if (!radius.numerator
                || (relative && radius.numerator > radius.denominator))
                return { Status::OutOfRange, r.radius };
            const uint64_t required
                = radius.numerator / radius.denominator
                  + (radius.numerator % radius.denominator != 0U ? 1U : 0U);
            if (!relative && required > bounds->minimum_width.pixels)
                bounds->minimum_width = { static_cast<uint32_t>(required),
                                          r.radius };
        }
        const auto horizontal = axis(fields, r.x, r.width, relative, false,
                                     &bounds->minimum_width);
        if (!horizontal.ok())
            return horizontal;
        return axis(fields, r.y, r.height, relative, false,
                    &bounds->minimum_height);
    }

    static MetadataNamedResult
    applied_dimension(Fields fields, uint32_t index,
                      NamedRegionDimension* out) noexcept
    {
        ExactRatio value;
        const Status status = number(fields[index].value, &value);
        if (status != Status::Ok)
            return { status, index };
        if (!value.numerator || value.numerator % value.denominator)
            return { Status::OutOfRange, index };
        *out = { static_cast<uint32_t>(value.numerator / value.denominator),
                 index };
        return {};
    }

    static MetadataNamedResult validate_mwg(Fields fields,
                                            const Region& dimensions,
                                            std::span<const Region> regions,
                                            NamedRegionBounds* bounds) noexcept
    {
        if (dimensions.first == kMissing)
            return {};
        if (dimensions.width == kMissing || dimensions.height == kMissing
            || dimensions.unit == kMissing || regions.empty())
            return { Status::InvalidValue, dimensions.first };
        if (fields[dimensions.unit].value != "pixel")
            return { Status::InvalidValue, dimensions.unit };
        auto result = applied_dimension(fields, dimensions.width,
                                        &bounds->applied_width);
        if (!result.ok())
            return result;
        result = applied_dimension(fields, dimensions.height,
                                   &bounds->applied_height);
        if (!result.ok())
            return result;
        for (const auto& r : regions) {
            if (r.x == kMissing || r.y == kMissing || r.width == kMissing
                || r.height == kMissing || r.unit == kMissing)
                return { Status::InvalidValue, r.first };
            if (fields[r.unit].value != "normalized")
                return { Status::InvalidValue, r.unit };
            result = axis(fields, r.x, r.width, true, true,
                          &bounds->minimum_width);
            if (!result.ok())
                return result;
            result = axis(fields, r.y, r.height, true, true,
                          &bounds->minimum_height);
            if (!result.ok())
                return result;
        }
        return {};
    }

    static void set_geometry(Region& r, View name, uint32_t i) noexcept
    {
        if (name == "rbShape")
            r.shape = i;
        else if (name == "rbUnit" || name == "unit")
            r.unit = i;
        else if (name == "rbX" || name == "x")
            r.x = i;
        else if (name == "rbY" || name == "y")
            r.y = i;
        else if (name == "rbW" || name == "w")
            r.width = i;
        else if (name == "rbH" || name == "h")
            r.height = i;
        else if (name == "rbRx")
            r.radius = i;
    }

    static void add_point(std::vector<Point>* points, uint32_t record,
                          uint32_t vertex, View name, uint32_t i)
    {
        for (auto& point : *points) {
            if (point.region != record || point.vertex != vertex)
                continue;
            (name == "rbX" ? point.x : point.y) = i;
            return;
        }
        Point point { record, vertex };
        (name == "rbX" ? point.x : point.y) = i;
        points->push_back(point);
    }

}  // namespace

MetadataNamedResult
validate_named_regions(Fields fields, std::span<const uint32_t> selected,
                       NamedRegionBounds* bounds) noexcept
{
    std::vector<Region> iptc;
    std::vector<Region> mwg;
    std::vector<Point> points;
    Region dimensions;
    for (const uint32_t i : selected) {
        View path         = fields[i].name;
        const bool is_mwg = path.starts_with(kMwg);
        if (is_mwg) {
            dimensions.first = std::min(dimensions.first, i);
            path.remove_prefix(kMwg.size());
            constexpr View applied = "AppliedToDimensions/stDim:";
            if (path.starts_with(applied)) {
                set_geometry(dimensions, path.substr(applied.size()), i);
                continue;
            }
            path.remove_prefix(View("RegionList[").size());
        } else if (path.starts_with(kIptc)) {
            path.remove_prefix(kIptc.size());
        } else {
            continue;
        }
        // Indices were already checked for density within each parent.
        const uint32_t record = take_index(&path);
        if (!record || record > selected.size())
            return { Status::InvalidValue, i };
        auto& regions = is_mwg ? mwg : iptc;
        if (regions.empty())
            regions.reserve(selected.size());
        if (regions.size() < record)
            regions.resize(record);
        Region& r = regions[record - 1U];
        r.first   = std::min(r.first, i);
        if (is_mwg) {
            constexpr View area = "Area/stArea:";
            if (path.starts_with(area))
                set_geometry(r, path.substr(area.size()), i);
        } else if (path == "rId") {
            for (const Region& other : iptc)
                if (other.id != kMissing
                    && fields[other.id].value == fields[i].value)
                    return { Status::Duplicate, i };
            r.id = i;
        } else if (path.starts_with(kVertices)) {
            path.remove_prefix(kVertices.size());
            const uint32_t vertex = take_index(&path);
            if (!vertex)
                return { Status::InvalidValue, i };
            r.first_vertex = std::min(r.first_vertex, i);
            if (points.empty())
                points.reserve(selected.size());
            add_point(&points, record, vertex, path, i);
        } else if (path.starts_with("RegionBoundary/")) {
            set_geometry(r, path.substr(View("RegionBoundary/").size()), i);
        }
    }
    for (const auto& r : iptc) {
        const auto result = validate_iptc(fields, r, bounds);
        if (!result.ok())
            return result;
    }
    for (const auto& point : points) {
        if (point.x == kMissing || point.y == kMissing)
            return { Status::InvalidValue, std::min(point.x, point.y) };
        const auto& r       = iptc[point.region - 1U];
        const bool relative = fields[r.unit].value == "relative";
        auto result         = axis(fields, point.x, kMissing, relative, false,
                                   &bounds->minimum_width);
        if (!result.ok())
            return result;
        result = axis(fields, point.y, kMissing, relative, false,
                      &bounds->minimum_height);
        if (!result.ok())
            return result;
    }
    const auto result = validate_mwg(fields, dimensions, mwg, bounds);
    if (!result.ok())
        return result;
    if ((bounds->applied_width.pixels
         && bounds->minimum_width.pixels > bounds->applied_width.pixels)
        || (bounds->applied_height.pixels
            && bounds->minimum_height.pixels > bounds->applied_height.pixels))
        return { Status::Conflict, dimensions.first };
    return {};
}

}  // namespace openmeta::detail
