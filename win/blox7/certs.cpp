#include "blox7.h"

#include <wincrypt.h>

#include <bearssl_pem.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <set>

namespace blox7 {
namespace {

struct Location {
  DWORD store;
  HKEY root;
  const wchar_t* key;
};

const Location kLocations[] = {
    {CERT_SYSTEM_STORE_LOCAL_MACHINE, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\SystemCertificates"},
    {CERT_SYSTEM_STORE_LOCAL_MACHINE_GROUP_POLICY, HKEY_LOCAL_MACHINE,
     L"SOFTWARE\\Policies\\Microsoft\\SystemCertificates"},
    {CERT_SYSTEM_STORE_LOCAL_MACHINE_ENTERPRISE, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\EnterpriseCertificates"},
    {CERT_SYSTEM_STORE_CURRENT_USER, HKEY_CURRENT_USER, L"Software\\Microsoft\\SystemCertificates"},
    {CERT_SYSTEM_STORE_CURRENT_USER_GROUP_POLICY, HKEY_CURRENT_USER,
     L"Software\\Policies\\Microsoft\\SystemCertificates"},
};

void mix(std::uint64_t* hash, const void* data, std::size_t size) {
  for (std::size_t i = 0; i < size; ++i) *hash = (*hash ^ static_cast<const BYTE*>(data)[i]) * 1099511628211ull;
}

void mix_tree(HKEY root, const std::wstring& path, std::uint64_t* hash) {
  HKEY key;
  if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return;
  FILETIME written{};
  RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                   &written);
  mix(hash, &root, sizeof root);
  mix(hash, path.data(), path.size() * sizeof(wchar_t));
  mix(hash, &written, sizeof written);
  wchar_t name[256];
  DWORD size = 256;
  for (DWORD i = 0; RegEnumKeyExW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
       ++i, size = 256)
    mix_tree(root, path + L"\\" + name, hash);
  RegCloseKey(key);
}

std::string stamp() {
  std::uint64_t hash = 14695981039346656037ull;
  mix(&hash, payload_id(), std::wcslen(payload_id()) * sizeof(wchar_t));
  if (const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleW(L"crypt32.dll"))) {
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const BYTE*>(dos) + dos->e_lfanew);
    mix(&hash, &nt->FileHeader.TimeDateStamp, sizeof nt->FileHeader.TimeDateStamp);
  }
  for (const Location& at : kLocations)
    for (const wchar_t* store : {L"Root", L"Disallowed"})
      mix_tree(at.root, std::wstring(at.key) + L"\\" + store, &hash);
  char line[32];
  std::snprintf(line, sizeof line, "# %016llx\n", static_cast<unsigned long long>(hash));
  return line;
}

HCERTSTORE local_stores(const wchar_t* name) {
  HCERTSTORE all = CertOpenStore(CERT_STORE_PROV_COLLECTION, 0, 0, 0, nullptr);
  if (!all) return nullptr;
  for (const Location& at : kLocations) {
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_REGISTRY_W, 0, 0,
                                     at.store | CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG, name);
    if (!store) continue;
    CertAddStoreToCollection(all, store, 0, 0);
    CertCloseStore(store, 0);
  }
  return all;
}

bool for_servers(PCCERT_CONTEXT cert) {
  DWORD size = 0;
  if (!CertGetEnhancedKeyUsage(cert, 0, nullptr, &size)) return false;
  std::vector<BYTE> data(size);
  auto* usage = reinterpret_cast<CERT_ENHKEY_USAGE*>(data.data());
  if (!CertGetEnhancedKeyUsage(cert, 0, usage, &size)) return false;
  if (!usage->cUsageIdentifier) return GetLastError() == static_cast<DWORD>(CRYPT_E_NOT_FOUND);
  for (DWORD i = 0; i < usage->cUsageIdentifier; ++i)
    if (!std::strcmp(usage->rgpszUsageIdentifier[i], szOID_PKIX_KP_SERVER_AUTH) ||
        !std::strcmp(usage->rgpszUsageIdentifier[i], szOID_ANY_ENHANCED_KEY_USAGE))
      return true;
  return false;
}

bool distrusted(HCERTSTORE disallowed, PCCERT_CONTEXT cert) {
  BYTE sha1[20];
  CRYPT_HASH_BLOB hash{sizeof sha1, sha1};
  if (!CertGetCertificateContextProperty(cert, CERT_SHA1_HASH_PROP_ID, sha1, &hash.cbData)) return true;
  PCCERT_CONTEXT found =
      CertFindCertificateInStore(disallowed, X509_ASN_ENCODING, 0, CERT_FIND_SHA1_HASH, &hash, nullptr);
  if (found) CertFreeCertificateContext(found);
  return found != nullptr;
}

}  // namespace

std::string windows_roots(const std::string& saved) {
  std::string pem = stamp();
  if (saved.rfind(pem, 0) == 0) return saved;
  HCERTSTORE roots = local_stores(L"Root"), disallowed = local_stores(L"Disallowed");
  if (roots && disallowed) {
    std::set<std::string> seen;
    for (PCCERT_CONTEXT cert = nullptr; (cert = CertEnumCertificatesInStore(roots, cert));) {
      const std::string der(reinterpret_cast<const char*>(cert->pbCertEncoded), cert->cbCertEncoded);
      if (!for_servers(cert) || distrusted(disallowed, cert) || !seen.insert(der).second) continue;
      std::string text(br_pem_encode(nullptr, nullptr, der.size(), "CERTIFICATE", BR_PEM_LINE64), '\0');
      br_pem_encode(text.data(), der.data(), der.size(), "CERTIFICATE", BR_PEM_LINE64);
      pem += text;
    }
  } else {
    pem.clear();
  }
  if (roots) CertCloseStore(roots, 0);
  if (disallowed) CertCloseStore(disallowed, 0);
  return pem;
}

}  // namespace blox7
