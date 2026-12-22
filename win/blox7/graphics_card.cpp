#include <d3d10.h>
#include <dxgi1_6.h>
#include <cfgmgr32.h>
#include <setupapi.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>

#include "blox7.h"
#include "forced_flags.h"

namespace blox7 {
namespace {

std::wstring device_text(HDEVINFO set, SP_DEVINFO_DATA* device, DWORD property) {
  wchar_t text[1024] = L"";
  DWORD size = 0;
  if (!SetupDiGetDeviceRegistryPropertyW(set, device, property, nullptr, reinterpret_cast<BYTE*>(text),
                                         sizeof text - 2 * sizeof(wchar_t), &size))
    return {};
  return std::wstring(text, size / sizeof(wchar_t));
}

DWORD device_number(HDEVINFO set, SP_DEVINFO_DATA* device, DWORD property) {
  DWORD value = 0, size = 0;
  return SetupDiGetDeviceRegistryPropertyW(set, device, property, nullptr, reinterpret_cast<BYTE*>(&value), sizeof value, &size) ? value : 0;
}

std::wstring driver_text(const std::wstring& driver, const wchar_t* name) {
  wchar_t text[128] = L"";
  DWORD size = sizeof text;
  const std::wstring key = L"SYSTEM\\CurrentControlSet\\Control\\Class\\" + driver;
  if (driver.empty() || RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS)
    return {};
  return text;
}

bool windows_own_driver(const std::wstring& service) {
  return std::ranges::any_of(std::initializer_list<const wchar_t*>{L"vga", L"VgaSave", L"BasicDisplay"},
                             [&](const wchar_t* own) { return _wcsicmp(service.c_str(), own) == 0; });
}

std::wstring maker(unsigned vendor) {
  switch (vendor) {
    case 0x1002: return L"AMD ";
    case 0x10de: return L"NVIDIA ";
    case 0x8086: return L"Intel ";
    case 0x1106: return L"VIA ";
    case 0x1039: return L"SiS ";
    case 0x102b: return L"Matrox ";
    default: return {};
  }
}

const GraphicsCard* bare_card(const std::vector<GraphicsCard>& cards) {
  const auto bare = std::ranges::find_if(cards, [](const GraphicsCard& card) { return !card.has_driver; });
  return bare == cards.end() ? nullptr : &*bare;
}

std::string card_id(const GraphicsCard& card) {
  char id[16];
  std::snprintf(id, sizeof id, "%04x:%04x", card.vendor, card.device);
  return id;
}

}  // namespace

void mark_cards_without_directx10(std::vector<GraphicsCard>* cards) {
  HMODULE dxgi = system_library(L"dxgi.dll");
  using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
  const auto create = dxgi ? reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory")) : nullptr;
  IDXGIFactory* factory = nullptr;
  if (!create || FAILED(create(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory)))) return;
  IDXGIAdapter* adapter = nullptr;
  for (UINT i = 0; SUCCEEDED(factory->EnumAdapters(i, &adapter)); ++i) {
    DXGI_ADAPTER_DESC desc{};
    LARGE_INTEGER version{};
    if (SUCCEEDED(adapter->GetDesc(&desc)) && FAILED(adapter->CheckInterfaceSupport(__uuidof(ID3D10Device), &version)))
      for (GraphicsCard& card : *cards)
        if (card.vendor == desc.VendorId && card.device == desc.DeviceId) card.too_old = true;
    adapter->Release();
  }
  factory->Release();
}

std::string cards_without_directx10(const std::vector<GraphicsCard>& cards) {
  std::string ids;
  for (const GraphicsCard& card : cards)
    if (card.too_old && ids.find(card_id(card)) == std::string::npos) ids += (ids.empty() ? "" : ",") + card_id(card);
  return ids;
}

void recall_cards_without_directx10(std::vector<GraphicsCard>* cards, const std::string& ids) {
  for (GraphicsCard& card : *cards) card.too_old = ids.find(card_id(card)) != std::string::npos;
}

void drop_second_functions(std::vector<GraphicsCard>* cards) {
  const std::vector<GraphicsCard> all = *cards;
  std::erase_if(*cards, [&](const GraphicsCard& card) {
    return LOWORD(card.address) != 0 && std::ranges::any_of(all, [&](const GraphicsCard& first) {
             return first.vendor == card.vendor && first.bus == card.bus && first.address == (card.address & 0xFFFF0000u);
           });
  });
}

std::vector<GraphicsCard> listed_cards() {
  std::vector<GraphicsCard> cards;
  HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"PCI", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
  if (set == INVALID_HANDLE_VALUE) return cards;
  SP_DEVINFO_DATA device{};
  device.cbSize = sizeof device;
  for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &device); ++i) {
    const std::wstring ids = device_text(set, &device, SPDRP_HARDWAREID);
    GraphicsCard card;
    if ((ids + device_text(set, &device, SPDRP_COMPATIBLEIDS)).find(L"CC_03") == std::wstring::npos ||
        std::swscanf(ids.c_str(), L"PCI\\VEN_%4x&DEV_%4x", &card.vendor, &card.device) != 2)
      continue;
    card.bus = device_number(set, &device, SPDRP_BUSNUMBER);
    card.address = device_number(set, &device, SPDRP_ADDRESS);
    ULONG status = 0;
    CM_Get_DevNode_Status(&status, &card.problem, device.DevInst, 0);
    const std::wstring driver = device_text(set, &device, SPDRP_DRIVER).c_str();
    card.name = device_text(set, &device, SPDRP_DEVICEDESC).c_str();
    card.service = device_text(set, &device, SPDRP_SERVICE).c_str();
    card.provider = driver_text(driver, L"ProviderName");
    card.version = driver_text(driver, L"DriverVersion");
    card.has_driver = (status & DN_STARTED) && !card.service.empty() && !windows_own_driver(card.service);
    cards.push_back(card);
  }
  SetupDiDestroyDeviceInfoList(set);
  drop_second_functions(&cards);
  return cards;
}

std::vector<GraphicsCard> graphics_cards() {
  std::vector<GraphicsCard> cards = listed_cards();
  mark_cards_without_directx10(&cards);
  return cards;
}

std::wstring graphics_trouble(const std::vector<GraphicsCard>& cards) {
  if (cards.empty() || std::ranges::any_of(cards, [](const GraphicsCard& card) { return card.has_driver && !card.too_old; }))
    return {};
  if (const GraphicsCard* bare = bare_card(cards))
    return L"Windows has no driver for your " + maker(bare->vendor) + L"graphics card, install it first.";
  std::wstring name = cards.front().name;
  for (const wchar_t* brand : {L"NVIDIA ", L"AMD ", L"ATI "})
    if (name.rfind(brand, 0) == 0) name.erase(0, std::wcslen(brand));
  return name + (kDirect3D9Included ? L" has no DirectX 10, Blox7 starts it on Direct3D 9." : L" has no DirectX 10, try WARP in Settings.");
}

std::wstring driver_search(const std::vector<GraphicsCard>& cards) {
  const GraphicsCard* bare = graphics_trouble(cards).empty() ? nullptr : bare_card(cards);
  if (!bare) return {};
  wchar_t link[128];
  std::swprintf(link, 128, L"https://www.catalog.update.microsoft.com/Search.aspx?q=PCI%%5CVEN_%04X%%26DEV_%04X", bare->vendor, bare->device);
  return link;
}

std::wstring graphics_line(const std::vector<GraphicsCard>& cards) {
  std::wstring line = L"[launcher] graphics:";
  if (cards.empty()) return line + L" Windows lists no graphics card";
  for (const GraphicsCard& card : cards) {
    wchar_t id[32];
    std::swprintf(id, 32, L" %04x:%04x ", card.vendor, card.device);
    line += (&card == &cards.front() ? L"" : L" |") + (id + card.name);
    line += card.version.empty() ? L", no driver" : L", driver " + card.version + L" from " + card.provider;
    if (!card.has_driver && !card.version.empty()) line += L" (" + card.service + L", not the card's own)";
    if (card.problem) line += L", problem code " + std::to_wstring(card.problem);
    if (card.too_old) line += L", no DirectX 10";
  }
  return line;
}

}  // namespace blox7
