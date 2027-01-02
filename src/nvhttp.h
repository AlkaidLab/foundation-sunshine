/**
 * @file src/nvhttp.h
 * @brief Declarations for the nvhttp (GameStream) server.
 */
// macros
#pragma once

// standard includes
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// lib includes
#include "src/http/server.h"
#include <boost/property_tree/ptree.hpp>
#include <nlohmann/json.hpp>
// local includes
#include "client_family.h"
#include "crypto.h"
#include "remote_connect/types.h"
#include "thread_safe.h"

/**
 * @brief Contains all the functions and variables related to the nvhttp (GameStream) server.
 */
namespace nvhttp {

  /**
   * @brief The protocol version.
   * @details The version of the GameStream protocol we are mocking.
   * @note The negative 4th number indicates to Moonlight that this is Sunshine.
   */
  constexpr auto VERSION = "7.1.431.-1";

  /**
   * @brief The GFE version we are replicating.
   */
  constexpr auto GFE_VERSION = "3.23.0.74";

  /**
   * @brief The HTTP port, as a difference from the config port.
   */
  constexpr auto PORT_HTTP = 0;

  /**
   * @brief The HTTPS port, as a difference from the config port.
   */
  constexpr auto PORT_HTTPS = -5;

  /**
   * @brief Start the nvhttp server.
   * @examples
   * nvhttp::start();
   * @examples_end
   */
  void
  start();
  /**
   * @brief Setup the nvhttp server.
   * @param pkey
   * @param cert
   */
  void
  setup(const std::string &pkey, const std::string &cert);

  using SunshineHTTPS = web::PairedHTTPS;

  using req_https_t = std::shared_ptr<typename web::ServerBase<SunshineHTTPS>::Request>;

  // Install after registering the paired routes, immediately before starting the listener.
  void
  protect_remote_routes(web::Server<SunshineHTTPS> &server, const std::function<bool(const req_https_t &)> &allowed);

  /// Return the UUID authenticated by the paired client certificate on this
  /// request's TLS connection. An empty value means no paired identity exists.
  std::string
  get_client_cert_uuid_from_request(req_https_t request);

  enum class PAIR_PHASE {
    NONE,  ///< Sunshine is not in a pairing phase
    GETSERVERCERT,  ///< Sunshine is in the get server certificate phase
    CLIENTCHALLENGE,  ///< Sunshine is in the client challenge phase
    SERVERCHALLENGERESP,  ///< Sunshine is in the server challenge response phase
    CLIENTPAIRINGSECRET  ///< Sunshine is in the client pairing secret phase
  };

  struct invite_consent_t {
    std::string invite_id;
    std::string pairing_id;
  };

  struct pair_session_t {
    struct {
      std::string uniqueID = {};
      std::string cert = {};
      std::string name = {};
      client_family::observation_t family_observation = {};
    } client;

    invite_consent_t consent;
    std::unique_ptr<crypto::aes_t> cipher_key = {};
    std::vector<uint8_t> clienthash = {};

    std::string serversecret = {};
    std::string serverchallenge = {};

    struct {
      util::Either<
        std::shared_ptr<typename web::ServerBase<web::HTTP>::Response>,
        std::shared_ptr<typename web::ServerBase<SunshineHTTPS>::Response>>
        response;
      std::string salt = {};
    } async_insert_pin;

    /**
     * @brief used as a security measure to prevent out of order calls
     */
    PAIR_PHASE last_phase = PAIR_PHASE::NONE;
    std::string peer_address;
    std::chrono::steady_clock::time_point handshake_deadline {};
  };

  /**
   * @brief removes the temporary pairing session
   * @param sess
   */
  void
  remove_session(const pair_session_t &sess);

  /**
   * @brief Pair, phase 1
   *
   * Moonlight will send a salt and client certificate, we'll also need the user provided pin.
   *
   * PIN and SALT will be used to derive a shared AES key that needs to be stored
   * in order to be used to decrypt_symmetric in the next phases.
   *
   * At this stage we only have to send back our public certificate.
   */
  void
  getservercert(pair_session_t &sess, boost::property_tree::ptree &tree, const std::string &pin, const std::string &client_name);

  /**
   * @brief Pair, phase 2
   *
   * Using the AES key that we generated in phase 1 we have to decrypt the client challenge,
   *
   * We generate a SHA256 hash with the following:
   *  - Decrypted challenge
   *  - Server certificate signature
   *  - Server secret: a randomly generated secret
   *
   * The hash + server_challenge will then be AES encrypted and sent as the `challengeresponse` in the returned XML
   */
  void
  clientchallenge(pair_session_t &sess, boost::property_tree::ptree &tree, const std::string &challenge);

  /**
   * @brief Pair, phase 3
   *
   * Moonlight will send back a `serverchallengeresp`: an AES encrypted client hash,
   * we have to send back the `pairingsecret`:
   * using our private key we have to sign the certificate_signature + server_secret (generated in phase 2)
   */
  void
  serverchallengeresp(pair_session_t &sess, boost::property_tree::ptree &tree, const std::string &encrypted_response);

  /**
   * @brief Pair, phase 4 (final)
   *
   * We now have to use everything we exchanged before in order to verify and finally pair the clients
   *
   * We'll check the client_hash obtained at phase 3, it should contain the following:
   *   - The original server_challenge
   *   - The signature of the X509 client_cert
   *   - The unencrypted client_pairing_secret
   * We'll check that SHA256(server_challenge + client_public_cert_signature + client_secret) == client_hash
   *
   * Then using the client certificate public key we should be able to verify that
   * the client secret has been signed by Moonlight
   */
  void
  clientpairingsecret(pair_session_t &sess, std::shared_ptr<safe::queue_t<crypto::x509_t>> &add_cert, boost::property_tree::ptree &tree, const std::string &client_pairing_secret);

  /**
   * @brief Compare the user supplied pin to the Moonlight pin.
   * @param pin The user supplied pin.
   * @param name The user supplied name.
   * @return `true` if the pin is correct, `false` otherwise.
   * @examples
   * bool pin_status = nvhttp::pin("1234", "laptop");
   * @examples_end
   */
  bool
  pin(std::string pin, std::string name);

  /**
   * @brief A pairing request that is waiting for its PIN.
   *
   * The id is opaque and server-generated. It is deliberately independent of
   * the client certificate and of the client-supplied uniqueid.
   */
  struct pending_pair_request_t {
    std::string id;
    remote_connect::connection_source_t source;
    std::string device_name;
    std::int64_t started_at = 0;  ///< Unix time in seconds.
    std::int64_t expires_at = 0;  ///< Unix time in seconds.
  };

  struct pending_pair_snapshot_t {
    std::uint64_t generation = 0;
    std::vector<pending_pair_request_t> requests;
  };

  /**
   * @brief Return the live pending-PIN requests.
   *
   * Expired requests are removed first and their waiting clients receive the
   * same 408 response as the existing timeout path. Callers must not infer
   * client identity from the returned id.
   */
  pending_pair_snapshot_t
  get_pending_pair_requests();

  /**
   * @brief Wait until the pending set changes or the timeout elapses.
   *
   * Used by the authenticated long-poll endpoint. The wait is bounded by the
   * caller and never holds the web server's worker threads.
   */
  bool
  wait_for_pending_pair_change(std::uint64_t generation, std::chrono::milliseconds timeout);

  /**
   * @brief Apply a PIN to one pending request, or to the oldest one when
   * request_id is empty.
   */
  bool
  pin_for_pending_request(const std::string &request_id, std::string pin, std::string name, const std::string &approved_invite = {});

  /**
   * @brief Reject one pending request and answer its waiting client.
   */
  bool
  reject_pending_pair_request(const std::string &request_id);

  void
  cancel_pending_invite(std::string_view invite_id);

#ifdef SUNSHINE_TESTS
  void
  set_pending_pair_timeout_for_test(std::chrono::milliseconds timeout);
  void
  set_pair_handshake_timeout_for_test(std::chrono::milliseconds timeout);
  void
  reset_pairing_sessions_for_test();
  /// Record a completed pairing without the handshake.
  void
  add_paired_client_for_test(const std::string &name, std::string cert, client_family::record_t family, invite_consent_t consent = {});
#endif

  /**
   * @brief Remove single client.
   * @examples
   * nvhttp::unpair_client("4D7BB2DD-5704-A405-B41C-891A022932E1");
   * @examples_end
   * @return 1 when the client was removed; with an unreadable state file the
   *         rebuild path returns 1 too even if rewriting the file fails, so
   *         1 does not guarantee the file was updated. 0 when no client
   *         matched, and -1 when the state file is readable but could not be
   *         saved (the client is kept and stays paired).
   */
  int
  unpair_client(std::string uniqueid);

  /**
   * @brief Rename a paired client.
   * @param uuid The unique ID of the client to rename.
   * @param new_name The new display name for the client.
   * @return True if the client was found and renamed.
   */
  bool
  rename_client(const std::string &uuid, const std::string &new_name);

  /**
   * @brief Record the wall-clock end (Unix ms) of a streaming session for a paired client.
   * @param uuid The unique ID of the client whose session ended.
   * @param timestamp_ms Unix epoch milliseconds; moves backwards are ignored.
   * @return True if the client was found and the mark was persisted.
   */
  bool
  touch_client_last_session(const std::string &uuid, std::int64_t timestamp_ms);

  /// Change connection permission without removing pairing or display settings.
  bool
  set_client_enabled(const std::string &uuid, bool enabled);
  bool
  is_client_enabled(const std::string &uuid);

  // Compare against the currently enabled certificate for this pairing.
  bool
  client_certificate_matches(const std::string &uuid, const std::array<std::uint8_t, 32> &sha256);

  std::string
  consume_invite_consent(const std::string &uuid, const std::string &invite_id);

  /**
   * @brief Merge request evidence into the family record of one paired client.
   *
   * The client is identified by the UUID its paired certificate maps to. This
   * never changes pairing or authorization and performs no network access.
   * @return The merged record, or an empty record when the UUID is not paired.
   */
  client_family::record_t
  observe_client_family(std::string_view client_uuid, const client_family::observation_t &observation);

  /// The stored identity of one paired client.
  struct paired_client_t {
    std::string name;
    client_family::record_t family;
  };

  /**
   * @brief Look up a paired client by the UUID its certificate maps to.
   * @return The stored name and client family, or nothing when the UUID is not paired.
   */
  std::optional<paired_client_t>
  find_paired_client(std::string_view client_uuid);

  /**
   * @brief Get all paired clients.
   * @return The list of all paired clients.
   * @examples
   * nlohmann::json clients = nvhttp::get_all_clients();
   * @examples_end
   */
  nlohmann::json
  get_all_clients();

  std::string
  get_pair_name();

  /**
   * @brief Set a preset PIN for QR code pairing.
   * @param pin The PIN to preset (4 digits).
   * @param name The client name to use for pairing.
   * @param timeout_seconds How long the preset PIN is valid (default 120s).
   * @return True if the preset PIN was set successfully.
   */
  bool
  set_preset_pin(const std::string &pin, const std::string &name, int timeout_seconds = 120);

  /**
   * @brief Atomically get and clear the preset PIN if it's still valid.
   * @return The preset PIN string, or empty string if expired/not set.
   */
  std::string
  consume_preset_pin();

  /**
   * @brief Clear any preset PIN (for cancel action).
   */
  void
  clear_preset_pin();

  /**
   * @brief Get the current QR pair status.
   * @return "active", "paired", "expired", or "inactive".
   */
  std::string
  get_qr_pair_status();

  /**
   * @brief Remove all paired clients.
   * @return False if saving failed and the pairings were kept.
   * @examples
   * nvhttp::erase_all_clients();
   * @examples_end
   */
  bool
  erase_all_clients();
}  // namespace nvhttp
