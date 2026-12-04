/**
 * @file src/platform/linux/portal_screencast.h
 * @brief Client half of the xdg-desktop-portal ScreenCast interface.
 *
 * Wayland has no way to read a window or output buffer directly; the portal hands the client a
 * PipeWire node instead. This class owns everything up to that point: the session, the source
 * selection and the request/response bookkeeping of the portal's asynchronous API. Consuming the
 * frames is `portal_capture.h`; the display backend built on both is `portal_display.h`.
 *
 * The portal answers most methods with an object path and then delivers the result as a unicast
 * `org.freedesktop.portal.Request.Response` signal, so every call here has to subscribe to the
 * predicted path *before* it sends the request — see portal_paths.h.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace platf::linux_portal {

  // ScreenCast capabilities, read from the portal's D-Bus properties.
  struct screencast_caps_t {
    std::uint32_t version { 0 };
    std::uint32_t source_types { 0 };
    std::uint32_t cursor_modes { 0 };
  };

  // Source and cursor bits as defined by the ScreenCast interface.
  namespace source {
    constexpr std::uint32_t monitor = 1;
    constexpr std::uint32_t window = 2;
    constexpr std::uint32_t virtual_display = 4;
  }  // namespace source

  namespace cursor {
    constexpr std::uint32_t hidden = 1;
    constexpr std::uint32_t embedded = 2;
    constexpr std::uint32_t metadata = 4;
  }  // namespace cursor

  // One entry of the `streams` result of Start.
  struct stream_info_t {
    std::uint32_t pipewire_node { 0 };
    std::uint32_t source_type { 0 };
    int width { 0 };
    int height { 0 };
  };

  // The result of Start: the nodes to consume plus the token to use next time.
  struct start_result_t {
    std::vector<stream_info_t> streams;
    std::string restore_token;
  };

  /**
   * @brief One open ScreenCast session on the user session bus.
   *
   * Everything is best-effort: a host without a portal (no `XDG_RUNTIME_DIR`, no
   * `org.freedesktop.portal.Desktop`, or a build without libsystemd) makes `open()` return null
   * with a reason, and the caller is expected to fall back to whole-desktop capture.
   */
  class screencast_t {
  public:
    /**
     * @brief Connect to the session bus and locate the portal's ScreenCast interface.
     * @param error Filled with the reason on failure.
     * @return The session client, or null.
     */
    static std::unique_ptr<screencast_t>
    open(std::string *error);

    ~screencast_t();

    screencast_t(const screencast_t &) = delete;
    screencast_t &
    operator=(const screencast_t &) = delete;

    /**
     * @brief Read `version`, `AvailableSourceTypes` and `AvailableCursorModes`.
     * @param error Filled with the reason when the portal cannot be queried.
     */
    std::optional<screencast_caps_t>
    capabilities(std::string *error);

    /**
     * @brief Create the session this object speaks for.
     *
     * Sends both `handle_token` and `session_handle_token`; the portal aborts itself when the
     * latter is missing, so it is not optional.
     */
    bool
    create_session(std::string *error);

    /**
     * @brief Ask the session to capture `types` with the given cursor mode.
     *
     * Unlike Start this never shows UI; the choice is stored in the session. A `restore_token`
     * from a previous Start plus a non-zero `persist_mode` (1 = persist until revoked, 2 = persist
     * until the session is restarted) lets the portal restore that source without a picker.
     */
    bool
    select_sources(std::uint32_t types, std::uint32_t cursor_modes, bool multiple,
      const std::string &restore_token, std::uint32_t persist_mode, std::string *error);

    /**
     * @brief Start the stream and return the PipeWire node(s) plus the token for the next session.
     *
     * This is the call that can show the picker; a client that must not interrupt the user has to
     * accept that the portal may answer with `code = 1` (cancelled by the user). The token is empty
     * when the portal did not persist the session.
     */
    std::optional<start_result_t>
    start(std::string *error);

    /**
     * @brief Create the session, select the sources and start it, falling back when a token is stale.
     *
     * A token persists across Sunshine restarts, so it can outlive the source it names: the portal
     * may have restarted, or the user may have deleted the monitor. That first attempt then fails
     * during SelectSources or Start; instead of giving up, this closes the session, creates a new
     * one and asks again without the token, which makes the portal show its picker again.
     *
     * @param restore_token Token from a previous Start, empty for a fresh session.
     * @param persist_mode Non-zero to ask the portal to hand back a token for next time.
     * @param used_token Filled with the token that was actually passed to the portal (`""` when the
     *        fallback ran), so the caller can forget a token the portal no longer accepts.
     */
    std::optional<start_result_t>
    start_session(std::uint32_t types, std::uint32_t cursor_modes, bool multiple,
      const std::string &restore_token, std::uint32_t persist_mode, std::string *used_token,
      std::string *error);

    /**
     * @brief Ask for a PipeWire remote fd the client can connect with.
     * @return A freshly dup'ed fd (caller closes), or -1.
     */
    int
    open_pipewire_remote(std::string *error);

    // Object path of the session, empty until create_session() succeeded.
    const std::string &
    session_handle() const;

    /**
     * @brief Whether the portal closed the session (source revoked, window closed, portal exit).
     *
     * The portal announces it with the session's `Closed` signal, which this pumps from the bus
     * without blocking; the capture loop can therefore poll it between frames and end the stream
     * instead of consuming a node that will never deliver another buffer.
     */
    bool
    session_closed();

    // Close the session if one is open; the destructor calls this too.
    void
    close();

  private:
    screencast_t();

    struct impl_t;
    std::unique_ptr<impl_t> impl;
  };

}  // namespace platf::linux_portal
