#pragma once

#include <functional>
#include <stop_token>
#include <string>

namespace confighttp::qq_mail {
  bool authenticate_mailbox(const std::string &email, const std::string &authorization);
  struct pairing_mail {
    int status;
    std::string message;
    std::string secret;
  };
  void listen_mailbox(std::stop_token stop, int port, const std::string &host_id, std::function<std::string()> address);
  pairing_mail claim(const std::string &id, const std::string &pem);
  enum class logout_result { done, changed, failed };
  logout_result disconnect_mailbox(const std::string &expected_email);
  std::string connected_email();
}
