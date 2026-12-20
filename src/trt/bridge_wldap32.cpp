// tiramisu/src/trt/bridge_wldap32.cpp
// WLDAP32.dll runtime bridge / fallback surface.
// Provides honest MSIX-safe failure stubs (LDAP_SERVER_DOWN / NULL), thread-local
// LdapGetLastError, and real LdapMapErrorToWin32 translation.
// Registered with route TRT_ROUTE_SYSTEM so that on console the OS's real
// wldap32.dll is preferred if present, falling back to these stubs.
#include "bridge_wldap32.h"
#include "trt.h"
#include <stdio.h>
#include <string.h>

extern "C" {

static thread_local u32 g_ldap_last_err = 0;

static const char* k_err_str_a = "LDAP server down";
static const u16 k_err_str_w[] = {'L','D','A','P',' ','s','e','r','v','e','r',
                                  ' ','d','o','w','n',0};

const char* TRT_GUEST_ABI trt_ldap_err2string(int err) {
  (void)err;
  return k_err_str_a;
}

const u16* TRT_GUEST_ABI trt_ldap_err2stringW(int err) {
  (void)err;
  return k_err_str_w;
}

void* TRT_GUEST_ABI trt_ldap_first_entry(void* ld, void* res) {
  (void)ld; (void)res;
  return nullptr;
}

void* TRT_GUEST_ABI trt_ldap_next_entry(void* ld, void* entry) {
  (void)ld; (void)entry;
  return nullptr;
}

u32 TRT_GUEST_ABI trt_ldap_count_entries(void* ld, void* res) {
  (void)ld; (void)res;
  return 0;
}

u32 TRT_GUEST_ABI trt_ldap_count_values_len(void* vals) {
  (void)vals;
  return 0;
}

void* TRT_GUEST_ABI trt_ldap_get_dn(void* ld, void* entry) {
  (void)ld; (void)entry;
  return nullptr;
}

void* TRT_GUEST_ABI trt_ldap_first_attribute(void* ld, void* entry, void** ptr) {
  (void)ld; (void)entry;
  if (ptr) *ptr = nullptr;
  return nullptr;
}

void* TRT_GUEST_ABI trt_ldap_next_attribute(void* ld, void* entry, void* ptr) {
  (void)ld; (void)entry; (void)ptr;
  return nullptr;
}

void* TRT_GUEST_ABI trt_ldap_get_values_len(void* ld, void* entry, const void* target) {
  (void)ld; (void)entry; (void)target;
  return nullptr;
}

u32 TRT_GUEST_ABI trt_ldap_msgfree(void* lm) {
  (void)lm;
  return 0;
}

u32 TRT_GUEST_ABI trt_ldap_unbind_s(void* ld) {
  (void)ld;
  g_ldap_last_err = 0;
  return 0;
}

u32 TRT_GUEST_ABI trt_ldap_search_s(void* ld, const void* base, int scope,
                                    const void* filter, void* attrs,
                                    int attrsonly, void** res) {
  (void)ld; (void)base; (void)scope; (void)filter; (void)attrs; (void)attrsonly;
  if (res) *res = nullptr;
  g_ldap_last_err = 0x51;  // LDAP_SERVER_DOWN
  return 0x51;
}

u32 TRT_GUEST_ABI trt_ldap_simple_bind_s(void* ld, const void* dn, const void* passwd) {
  (void)ld; (void)dn; (void)passwd;
  g_ldap_last_err = 0x51;
  return 0x51;  // LDAP_SERVER_DOWN
}

u32 TRT_GUEST_ABI trt_ldap_bind_s(void* ld, const void* dn, const void* cred, u32 method) {
  (void)ld; (void)dn; (void)cred; (void)method;
  g_ldap_last_err = 0x51;
  return 0x51;
}

u32 TRT_GUEST_ABI trt_ldap_connect(void* ld, void* timeout) {
  (void)ld; (void)timeout;
  g_ldap_last_err = 0x51;
  return 0x51;
}

void TRT_GUEST_ABI trt_ldap_value_free_len(void* vals) {
  (void)vals;
}

void* TRT_GUEST_ABI trt_ldap_init(const void* host, u32 port) {
  (void)host; (void)port;
  g_ldap_last_err = 0x51;
  return nullptr;
}

void* TRT_GUEST_ABI trt_ldap_sslinit(const void* host, u32 port, int secure) {
  (void)host; (void)port; (void)secure;
  g_ldap_last_err = 0x51;
  return nullptr;
}

void TRT_GUEST_ABI trt_ldap_memfree(void* block) {
  (void)block;
}

u32 TRT_GUEST_ABI trt_ldap_set_option(void* ld, int option, const void* invalue) {
  (void)ld; (void)option; (void)invalue;
  g_ldap_last_err = 0x51;
  return 0x51;  // LDAP_SERVER_DOWN
}

u32 TRT_GUEST_ABI trt_ldap_get_option(void* ld, int option, void* outvalue) {
  (void)ld; (void)option; (void)outvalue;
  g_ldap_last_err = 0x51;
  return 0x51;
}

void TRT_GUEST_ABI trt_ber_free(void* ber, int freebuf) {
  (void)ber; (void)freebuf;
}

u32 TRT_GUEST_ABI trt_LdapGetLastError(void) {
  return g_ldap_last_err;
}

u32 TRT_GUEST_ABI trt_LdapMapErrorToWin32(u32 ldap_err) {
  switch (ldap_err) {
    case 0x00: return 0u;      // LDAP_SUCCESS -> ERROR_SUCCESS
    case 0x03: return 1460u;   // LDAP_TIMELIMIT_EXCEEDED -> ERROR_TIMEOUT
    case 0x07: return 50u;     // LDAP_AUTH_METHOD_NOT_SUPPORTED -> ERROR_NOT_SUPPORTED
    case 0x20: return 8240u;   // LDAP_NO_SUCH_OBJECT -> ERROR_DS_NO_SUCH_OBJECT
    case 0x31: return 1326u;   // LDAP_INVALID_CREDENTIALS -> ERROR_LOGON_FAILURE
    case 0x32: return 5u;      // LDAP_INSUFFICIENT_RIGHTS -> ERROR_ACCESS_DENIED
    case 0x33: return 170u;    // LDAP_BUSY -> ERROR_BUSY
    case 0x34: return 1722u;   // LDAP_UNAVAILABLE -> RPC_S_SERVER_UNAVAILABLE
    case 0x51: return 1232u;   // LDAP_SERVER_DOWN -> ERROR_HOST_UNREACHABLE
    case 0x52: return 1359u;   // LDAP_LOCAL_ERROR -> ERROR_INTERNAL_ERROR
    case 0x55: return 1460u;   // LDAP_TIMEOUT -> ERROR_TIMEOUT
    case 0x59: return 87u;     // LDAP_PARAM_ERROR -> ERROR_INVALID_PARAMETER
    case 0x5A: return 8u;      // LDAP_NO_MEMORY -> ERROR_NOT_ENOUGH_MEMORY
    case 0x5B: return 1232u;   // LDAP_CONNECT_ERROR -> ERROR_HOST_UNREACHABLE
    case 0x5C: return 50u;     // LDAP_NOT_SUPPORTED -> ERROR_NOT_SUPPORTED
    default:   return 1359u;   // ERROR_INTERNAL_ERROR
  }
}

int trt_bridge_register_wldap32(void) {
  static const trt_named_fn k_fns[] = {
      {"#22", (void*)&trt_ldap_err2string},
      {"ldap_err2string", (void*)&trt_ldap_err2string},
      {"ldap_err2stringA", (void*)&trt_ldap_err2string},
      {"ldap_err2stringW", (void*)&trt_ldap_err2stringW},
      {"#26", (void*)&trt_ldap_first_entry},
      {"ldap_first_entry", (void*)&trt_ldap_first_entry},
      {"#27", (void*)&trt_ldap_next_entry},
      {"ldap_next_entry", (void*)&trt_ldap_next_entry},
      {"ldap_count_entries", (void*)&trt_ldap_count_entries},
      {"ldap_count_values_len", (void*)&trt_ldap_count_values_len},
      {"#30", (void*)&trt_ldap_get_dn},
      {"ldap_get_dn", (void*)&trt_ldap_get_dn},
      {"ldap_get_dnA", (void*)&trt_ldap_get_dn},
      {"ldap_get_dnW", (void*)&trt_ldap_get_dn},
      {"#32", (void*)&trt_ldap_first_attribute},
      {"ldap_first_attribute", (void*)&trt_ldap_first_attribute},
      {"ldap_first_attributeA", (void*)&trt_ldap_first_attribute},
      {"ldap_first_attributeW", (void*)&trt_ldap_first_attribute},
      {"#33", (void*)&trt_ldap_next_attribute},
      {"ldap_next_attribute", (void*)&trt_ldap_next_attribute},
      {"ldap_next_attributeA", (void*)&trt_ldap_next_attribute},
      {"ldap_next_attributeW", (void*)&trt_ldap_next_attribute},
      {"#35", (void*)&trt_ldap_get_values_len},
      {"ldap_get_values_len", (void*)&trt_ldap_get_values_len},
      {"ldap_get_values_lenA", (void*)&trt_ldap_get_values_len},
      {"ldap_get_values_lenW", (void*)&trt_ldap_get_values_len},
      {"#41", (void*)&trt_ldap_msgfree},
      {"ldap_msgfree", (void*)&trt_ldap_msgfree},
      {"#46", (void*)&trt_ldap_unbind_s},
      {"ldap_unbind_s", (void*)&trt_ldap_unbind_s},
      {"ldap_unbind", (void*)&trt_ldap_unbind_s},
      {"#50", (void*)&trt_ldap_search_s},
      {"ldap_search_s", (void*)&trt_ldap_search_s},
      {"ldap_search_sA", (void*)&trt_ldap_search_s},
      {"ldap_search_sW", (void*)&trt_ldap_search_s},
      {"#60", (void*)&trt_ldap_simple_bind_s},
      {"ldap_simple_bind_s", (void*)&trt_ldap_simple_bind_s},
      {"ldap_simple_bind_sA", (void*)&trt_ldap_simple_bind_s},
      {"ldap_simple_bind_sW", (void*)&trt_ldap_simple_bind_s},
      {"ldap_bind_s", (void*)&trt_ldap_bind_s},
      {"ldap_bind_sA", (void*)&trt_ldap_bind_s},
      {"ldap_bind_sW", (void*)&trt_ldap_bind_s},
      {"ldap_connect", (void*)&trt_ldap_connect},
      {"#79", (void*)&trt_ldap_value_free_len},
      {"ldap_value_free_len", (void*)&trt_ldap_value_free_len},
      {"#143", (void*)&trt_ldap_init},
      {"ldap_init", (void*)&trt_ldap_init},
      {"ldap_initA", (void*)&trt_ldap_init},
      {"ldap_initW", (void*)&trt_ldap_init},
      {"ldap_open", (void*)&trt_ldap_init},
      {"ldap_openA", (void*)&trt_ldap_init},
      {"ldap_openW", (void*)&trt_ldap_init},
      {"ldap_sslinit", (void*)&trt_ldap_sslinit},
      {"ldap_sslinitA", (void*)&trt_ldap_sslinit},
      {"ldap_sslinitW", (void*)&trt_ldap_sslinit},
      {"#200", (void*)&trt_ldap_memfree},
      {"ldap_memfree", (void*)&trt_ldap_memfree},
      {"ldap_memfreeA", (void*)&trt_ldap_memfree},
      {"ldap_memfreeW", (void*)&trt_ldap_memfree},
      {"#211", (void*)&trt_ldap_set_option},
      {"ldap_set_option", (void*)&trt_ldap_set_option},
      {"ldap_set_optionW", (void*)&trt_ldap_set_option},
      {"ldap_get_option", (void*)&trt_ldap_get_option},
      {"ldap_get_optionW", (void*)&trt_ldap_get_option},
      {"#301", (void*)&trt_ber_free},
      {"ber_free", (void*)&trt_ber_free},
      {"LdapGetLastError", (void*)&trt_LdapGetLastError},
      {"LdapMapErrorToWin32", (void*)&trt_LdapMapErrorToWin32},
  };
  trt_module_register("wldap32.dll", TRT_ROUTE_SYSTEM, k_fns,
                      (int)(sizeof(k_fns) / sizeof(k_fns[0])));
  return 0;
}

}  // extern "C"
