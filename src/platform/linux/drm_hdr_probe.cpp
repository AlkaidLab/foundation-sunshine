/**
 * @file src/platform/linux/drm_hdr_probe.cpp
 * @brief Read the HDR intent of the DRM connector behind a compositor output.
 */
#include "drm_hdr_probe.h"

#include <drm_fourcc.h>
#include <drm_mode.h>
#include <fcntl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "src/logging.h"

using namespace std::string_view_literals;

namespace drm_hdr {
  namespace {
    std::string
    connector_name(const drmModeConnector *connector) {
      const char *type = drmModeGetConnectorTypeName(connector->connector_type);
      if (!type) {
        return {};
      }
      return std::string { type } + '-' + std::to_string(connector->connector_type_id);
    }

    int
    open_card(int index) {
      const std::string path = "/dev/dri/card" + std::to_string(index);
      return ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    }

    std::uint32_t
    hdr_blob_id(int drm_fd, std::uint32_t connector_id) {
      drmModeObjectProperties *props = drmModeObjectGetProperties(drm_fd, connector_id, DRM_MODE_OBJECT_CONNECTOR);
      if (!props) {
        return 0;
      }

      std::uint32_t blob_id = 0;
      for (std::uint32_t i = 0; i < props->count_props && blob_id == 0; ++i) {
        drmModePropertyRes *prop = drmModeGetProperty(drm_fd, props->props[i]);
        if (!prop) {
          continue;
        }
        if (std::strcmp(prop->name, "HDR_OUTPUT_METADATA") == 0) {
          blob_id = static_cast<std::uint32_t>(props->prop_values[i]);
        }
        drmModeFreeProperty(prop);
      }
      drmModeFreeObjectProperties(props);
      return blob_id;
    }
  }  // namespace

  bool
  blob_is_hdr(int drm_fd, std::uint32_t blob_id) {
    if (blob_id == 0) {
      return false;
    }

    drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(drm_fd, blob_id);
    if (!blob) {
      BOOST_LOG(error) << "Unable to get HDR metadata blob: "sv << strerror(errno);
      return false;
    }

    if (blob->length < sizeof(std::uint32_t) + sizeof(hdr_metadata_infoframe)) {
      BOOST_LOG(error) << "HDR metadata blob is too small: "sv << blob->length;
      drmModeFreePropertyBlob(blob);
      return false;
    }

    const auto *raw = static_cast<const hdr_output_metadata *>(blob->data);
    bool hdr = false;
    if (raw->metadata_type != 0) {  // HDMI_STATIC_METADATA_TYPE1
      BOOST_LOG(error) << "Unknown HDMI_STATIC_METADATA_TYPE value: "sv << raw->metadata_type;
    }
    else if (raw->hdmi_metadata_type1.metadata_type != 0) {  // Static Metadata Type 1
      BOOST_LOG(error) << "Unknown secondary metadata type value: "sv << raw->hdmi_metadata_type1.metadata_type;
    }
    else {
      // Same rule as kmsgrab: SDR is off, PQ and HLG are on, anything else is
      // treated as HDR with a warning.
      switch (raw->hdmi_metadata_type1.eotf) {
        case 0:  // HDMI_EOTF_TRADITIONAL_GAMMA_SDR
          break;
        case 1:  // HDMI_EOTF_TRADITIONAL_GAMMA_HDR
          BOOST_LOG(warning) << "Unsupported HDR EOTF: Traditional Gamma"sv;
          hdr = true;
          break;
        case 2:  // HDMI_EOTF_SMPTE_ST2084
          hdr = true;
          break;
        case 3:  // HDMI_EOTF_BT_2100_HLG
          BOOST_LOG(warning) << "Unsupported HDR EOTF: HLG"sv;
          hdr = true;
          break;
        default:
          BOOST_LOG(warning) << "Unsupported HDR EOTF: "sv << raw->hdmi_metadata_type1.eotf;
          hdr = true;
          break;
      }
    }

    drmModeFreePropertyBlob(blob);
    return hdr;
  }

  bool
  connector_hdr_enabled(const std::string &output_name) {
    if (output_name.empty()) {
      return false;
    }

    for (int card = 0; card < 10; ++card) {
      const int fd = open_card(card);
      if (fd < 0) {
        continue;
      }

      drmModeRes *resources = drmModeGetResources(fd);
      if (!resources) {
        ::close(fd);
        continue;
      }

      bool found = false;
      bool hdr = false;
      for (int i = 0; i < resources->count_connectors && !found; ++i) {
        drmModeConnector *connector = drmModeGetConnector(fd, resources->connectors[i]);
        if (!connector) {
          continue;
        }
        const auto name = connector_name(connector);
        // Wayland and XRandR both expose the "DP-1"/"HDMI-A-1" form; some
        // compositors prefix the card, so accept a suffix match too.
        if (name == output_name ||
            (!name.empty() && output_name.size() > name.size() &&
              output_name.compare(output_name.size() - name.size(), name.size(), name) == 0)) {
          found = true;
          if (const auto blob = hdr_blob_id(fd, resources->connectors[i]); blob != 0) {
            hdr = blob_is_hdr(fd, blob);
          }
        }
        drmModeFreeConnector(connector);
      }

      drmModeFreeResources(resources);
      ::close(fd);
      if (found) {
        return hdr;
      }
    }

    return false;
  }
}  // namespace drm_hdr
