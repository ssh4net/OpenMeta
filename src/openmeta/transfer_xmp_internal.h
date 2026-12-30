// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

namespace openmeta::detail {

inline bool
iptc_image_region(std::string_view ns, std::string_view path) noexcept
{
    return ns == "http://iptc.org/std/Iptc4xmpExt/2008-02-29/"
           && path.substr(0, path.find_first_of("/[")) == "ImageRegion";
}

inline bool
creation_region(std::string_view ns, std::string_view path) noexcept
{
    return iptc_image_region(ns, path)
           || (ns == "http://www.metadataworkinggroup.com/schemas/regions/"
               && path.substr(0, path.find_first_of("/[")) == "Regions");
}

inline bool
xmp_rdf_subject(std::string_view ns, std::string_view path) noexcept
{
    return ns == "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
           && path == "About";
}

// Match the complete root, including its declaration and all descendants.
// Dots in custom XML names are legal and do not separate path components.
inline bool
xmp_region_or_subject(std::string_view ns, std::string_view path) noexcept
{
    if (xmp_rdf_subject(ns, path) || creation_region(ns, path))
        return true;
    if (ns == "http://ns.microsoft.com/photo/1.2/")
        return path.substr(0, path.find_first_of("/[")) == "RegionInfo";
    return false;
}

// Identity, coordinates and auxiliary directories describe a specific image.
// Keep linked records together so a transfer cannot leave half a directory.
inline bool
image_bound_xmp(std::string_view ns, std::string_view path) noexcept
{
    if (xmp_region_or_subject(ns, path)
        || ns == "http://ns.adobe.com/hdr-gain-map/1.0/")
        return true;

    constexpr std::string_view google = "http://ns.google.com/photos/";
    if (!ns.starts_with(google))
        return false;
    ns.remove_prefix(google.size());
    if (ns == "dd/1.0/device/" || ns == "1.0/depthmap/" || ns == "1.0/image/"
        || ns == "1.0/focus/" || ns == "1.0/wt_refocus/"
        || ns == "1.0/gmaskmap/")
        return true;

    const auto name = path.substr(0, path.find_first_of("/["));
    if (ns == "1.0/container/")
        return name == "Directory";
    if (ns == "1.0/camera/")
        return name == "MotionPhoto" || name == "MotionPhotoVersion"
               || name == "MotionPhotoPresentationTimestampUs"
               || name == "MicroVideo" || name == "MicroVideoVersion"
               || name == "MicroVideoOffset"
               || name == "MicroVideoPresentationTimestampUs";
    if (ns == "1.0/panorama/")
        return name == "ProjectionType" || name == "UsePanoramaViewer"
               || name == "CroppedAreaImageWidthPixels"
               || name == "CroppedAreaImageHeightPixels"
               || name == "CroppedAreaLeftPixels"
               || name == "CroppedAreaTopPixels"
               || name == "FullPanoWidthPixels"
               || name == "FullPanoHeightPixels" || name == "PoseHeadingDegrees"
               || name == "PosePitchDegrees" || name == "PoseRollDegrees"
               || name == "InitialViewHeadingDegrees"
               || name == "InitialViewPitchDegrees"
               || name == "InitialViewRollDegrees"
               || name == "InitialViewVerticalFOVDegrees"
               || name == "InitialHorizontalFOVDegrees";
    return false;
}

}  // namespace openmeta::detail
