/**
 * @file src/platform/windows/firewall_user_scope.h
 * @brief Evaluate the local-user condition of a Windows firewall rule.
 *
 * INetFwRule3::LocalUserAuthorizedList carries the condition as an SDDL string.
 * The filtering engine grants the access right FWP_ACTRL_MATCH_FILTER to the
 * principals the condition allows, and AuthzAccessCheck answers the same
 * question for this process token.
 */
#pragma once

#include <windows.h>

#include <authz.h>
#include <fwptypes.h>
#include <sddl.h>

#include <memory>
#include <string>

#include "src/network_reachability.h"

namespace reachability {
  enum class firewall_user_match_e {
    matches,
    different,
    unknown,
  };

  class firewall_user_scope_t {
  public:
    firewall_user_scope_t() {
      HANDLE token = nullptr;
      if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
      if (AuthzInitializeResourceManager(AUTHZ_RM_FLAG_NO_AUDIT, nullptr, nullptr, nullptr, nullptr, &manager)) {
        AuthzInitializeContextFromToken(0, token, manager, nullptr, {}, nullptr, &context);
      }
      CloseHandle(token);
    }

    firewall_user_scope_t(const firewall_user_scope_t &) = delete;
    firewall_user_scope_t &
    operator=(const firewall_user_scope_t &) = delete;

    ~firewall_user_scope_t() {
      if (context) AuthzFreeContext(context);
      if (manager) AuthzFreeResourceManager(manager);
    }

    firewall_user_match_e
    match(const wchar_t *local_users) const {
      if (!local_users || !*local_users) return firewall_user_match_e::matches;

      PSECURITY_DESCRIPTOR raw_descriptor = nullptr;
      if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(local_users, SDDL_REVISION_1, &raw_descriptor, nullptr)) {
        return firewall_user_match_e::unknown;
      }
      std::unique_ptr<void, decltype(&LocalFree)> descriptor { raw_descriptor, LocalFree };
      BOOL dacl_present = FALSE;
      BOOL dacl_defaulted = FALSE;
      PACL dacl = nullptr;
      if (!GetSecurityDescriptorDacl(descriptor.get(), &dacl_present, &dacl, &dacl_defaulted)) {
        return firewall_user_match_e::unknown;
      }
      // A null DACL grants access to everyone; an empty DACL still needs an access check.
      if (dacl_present && !dacl) return firewall_user_match_e::matches;
      if (!context) return firewall_user_match_e::unknown;

      PSID owner = nullptr;
      BOOL owner_defaulted = FALSE;
      if (!GetSecurityDescriptorOwner(descriptor.get(), &owner, &owner_defaulted)) return firewall_user_match_e::unknown;
      if (!owner) {
        // Authz requires an owner. The Null SID supplies one without identifying any account.
        const std::wstring with_owner = std::wstring { L"O:S-1-0-0" } + local_users;
        PSECURITY_DESCRIPTOR owned_descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(with_owner.c_str(), SDDL_REVISION_1, &owned_descriptor, nullptr)) {
          return firewall_user_match_e::unknown;
        }
        descriptor.reset(owned_descriptor);
      }

      // Windows Filtering Platform uses this access right for security-descriptor conditions.
      AUTHZ_ACCESS_REQUEST request { .DesiredAccess = FWP_ACTRL_MATCH_FILTER };
      DWORD granted = 0;
      DWORD error = ERROR_SUCCESS;
      AUTHZ_ACCESS_REPLY reply { .ResultListLength = 1, .GrantedAccessMask = &granted, .Error = &error };
      if (!AuthzAccessCheck(0, context, &request, nullptr, descriptor.get(), nullptr, 0, &reply, nullptr)) {
        return firewall_user_match_e::unknown;
      }
      if (error == ERROR_SUCCESS && (granted & FWP_ACTRL_MATCH_FILTER) != 0) return firewall_user_match_e::matches;
      if (error == ERROR_ACCESS_DENIED) return firewall_user_match_e::different;
      return firewall_user_match_e::unknown;
    }

  private:
    AUTHZ_RESOURCE_MANAGER_HANDLE manager = nullptr;
    AUTHZ_CLIENT_CONTEXT_HANDLE context = nullptr;
  };

  struct firewall_port_policy_t {
    bool blocked = false;
    bool possible_block = false;
    bool allowed_all = false;
    bool allowed_partial = false;

    void
    consider(bool block, bool all_profiles, firewall_user_match_e user_match) {
      switch (user_match) {
        case firewall_user_match_e::different:
          return;
        case firewall_user_match_e::unknown:
          possible_block |= block;
          allowed_partial |= !block;
          return;
        case firewall_user_match_e::matches:
          blocked |= block;
          allowed_all |= !block && all_profiles;
          allowed_partial |= !block && !all_profiles;
          return;
      }
    }

    firewall_e
    verdict(bool default_allow, bool default_block) const {
      const bool denied_by_default = default_block && !default_allow && !allowed_all && !allowed_partial;
      if (blocked || denied_by_default) return firewall_e::blocked;
      if (possible_block) return firewall_e::unknown;
      if (allowed_all || default_allow) return firewall_e::allowed;
      return firewall_e::unknown;
    }
  };
}  // namespace reachability
