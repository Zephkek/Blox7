#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "blox7/graphics/roblox_renderer_checks.h"

namespace {

struct Gpu {
  const char* name;
  std::uint32_t vendor, id, api;
  VkPhysicalDeviceType type;
  VkResult with_reshade;
};

struct Fake {
  std::uint32_t loader = VK_MAKE_API_VERSION(0, 1, 4, 300);
  bool reshade = true;
  bool reshade_off = false;
  VkResult second_instance = VK_SUCCESS;
  std::vector<Gpu> gpus;
  std::vector<std::uint32_t> instances;
  std::vector<int> tried;
  int instances_alive = 0;
  int devices_alive = 0;
  int off_calls = 0;
};

Fake* f = nullptr;
int g_failures = 0;

void Expect(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

VkPhysicalDevice Handle(std::size_t index) { return reinterpret_cast<VkPhysicalDevice>(index + 1); }
const Gpu& Of(VkPhysicalDevice device) { return f->gpus[reinterpret_cast<std::size_t>(device) - 1]; }

VkResult CreateInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks*, VkInstance* instance) {
  if (!f->instances.empty() && f->second_instance != VK_SUCCESS) return f->second_instance;
  f->instances.push_back(info->pApplicationInfo->apiVersion);
  ++f->instances_alive;
  *instance = reinterpret_cast<VkInstance>(f->instances.size());
  return VK_SUCCESS;
}
void DestroyInstance(VkInstance, const VkAllocationCallbacks*) { --f->instances_alive; }
VkResult InstanceVersion(std::uint32_t* version) {
  *version = f->loader;
  return VK_SUCCESS;
}
VkResult EnumerateDevices(VkInstance, std::uint32_t* count, VkPhysicalDevice* devices) {
  const auto all = static_cast<std::uint32_t>(f->gpus.size());
  if (devices == nullptr) {
    *count = all;
    return VK_SUCCESS;
  }
  *count = std::min(*count, all);
  for (std::uint32_t i = 0; i < *count; ++i) devices[i] = Handle(i);
  return *count < all ? VK_INCOMPLETE : VK_SUCCESS;
}
void Properties(VkPhysicalDevice device, VkPhysicalDeviceProperties* properties) {
  *properties = {};
  std::snprintf(properties->deviceName, sizeof properties->deviceName, "%s", Of(device).name);
  properties->vendorID = Of(device).vendor;
  properties->deviceID = Of(device).id;
  properties->apiVersion = Of(device).api;
  properties->deviceType = Of(device).type;
}
void QueueFamilies(VkPhysicalDevice, std::uint32_t* count, VkQueueFamilyProperties* families) {
  *count = 2;
  if (families == nullptr) return;
  families[0] = {VK_QUEUE_TRANSFER_BIT, 1, 0, {}};
  families[1] = {VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT, 1, 0, {}};
}
VkResult Tools(VkPhysicalDevice, std::uint32_t* count, VkPhysicalDeviceToolProperties* tools) {
  if (tools == nullptr) {
    *count = f->reshade ? 2 : 1;
    return VK_SUCCESS;
  }
  std::snprintf(tools[0].layer, sizeof tools[0].layer, "VK_LAYER_other");
  if (f->reshade) std::snprintf(tools[1].layer, sizeof tools[1].layer, "VK_LAYER_reshade");
  return VK_SUCCESS;
}
VkResult CreateDevice(VkPhysicalDevice device, const VkDeviceCreateInfo* info, const VkAllocationCallbacks*,
                      VkDevice* out) {
  f->tried.push_back(static_cast<int>(reinterpret_cast<std::size_t>(device)) - 1);
  const bool complete = info->queueCreateInfoCount == 1 && info->pQueueCreateInfos[0].queueFamilyIndex == 1 &&
                        info->pQueueCreateInfos[0].queueCount == 1 && info->enabledExtensionCount == 1 &&
                        std::strcmp(info->ppEnabledExtensionNames[0], "VK_KHR_swapchain") == 0;
  Expect(complete, "the trial device asks for one drawing queue and the swapchain");
  Expect(f->instances.back() <= Of(device).api, "ReShade calls nothing this GPU does not have");
  if (Of(device).with_reshade != VK_SUCCESS) return Of(device).with_reshade;
  ++f->devices_alive;
  *out = reinterpret_cast<VkDevice>(1);
  return VK_SUCCESS;
}
void DestroyDevice(VkDevice, const VkAllocationCallbacks*) { --f->devices_alive; }

PFN_vkVoidFunction GetProc(VkInstance, const char* name) {
#define FN(vk, own) \
  if (std::strcmp(name, vk) == 0) return reinterpret_cast<PFN_vkVoidFunction>(own);
  FN("vkCreateInstance", CreateInstance)
  FN("vkDestroyInstance", DestroyInstance)
  FN("vkEnumerateInstanceVersion", InstanceVersion)
  FN("vkEnumeratePhysicalDevices", EnumerateDevices)
  FN("vkGetPhysicalDeviceProperties", Properties)
  FN("vkGetPhysicalDeviceQueueFamilyProperties", QueueFamilies)
  FN("vkGetPhysicalDeviceToolPropertiesEXT", Tools)
  FN("vkCreateDevice", CreateDevice)
  FN("vkDestroyDevice", DestroyDevice)
#undef FN
  return nullptr;
}

bool Says(const blox7::graphics::VulkanDeviceCheck& check, const char* text) {
  return check.log.find(text) != std::string::npos;
}

constexpr auto kCard = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
constexpr auto kBuiltIn = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
constexpr auto kCpu = VK_PHYSICAL_DEVICE_TYPE_CPU;
constexpr std::uint32_t k14 = VK_MAKE_API_VERSION(0, 1, 4, 325);
constexpr std::uint32_t k13 = VK_MAKE_API_VERSION(0, 1, 3, 280);
constexpr std::uint32_t k12 = VK_MAKE_API_VERSION(0, 1, 2, 175);

void NoReShade() {
  Fake fake;
  f = &fake;
  fake.reshade = false;
  fake.gpus = {{"new card", 0x10de, 0x1, k14, kCard, VK_SUCCESS}};
  const auto check = blox7::graphics::CheckVulkanDevice("");
  Expect(check.found && check.reshade_api_version == 0, "without ReShade: the card is found");
  Expect(fake.tried.empty() && fake.instances.size() == 1 && fake.off_calls == 0, "without ReShade: nothing extra");
  Expect(fake.instances_alive == 1, "the first instance stays");
}

void NewCard() {
  Fake fake;
  f = &fake;
  fake.gpus = {{"new card", 0x10de, 0x1, k14, kCard, VK_SUCCESS}};
  const auto check = blox7::graphics::CheckVulkanDevice("");
  Expect(check.found && check.reshade_api_version == fake.loader, "new card: ReShade stays, the API is the lower one");
  Expect(fake.instances.size() == 2 && fake.instances[1] == fake.loader, "new card: tried like Roblox does");
  Expect(fake.instances_alive == 1 && fake.devices_alive == 0 && fake.off_calls == 0, "new card: nothing left over");
}

void OldApi() {
  for (const std::uint32_t api : {k12, k13}) {
    Fake fake;
    f = &fake;
    fake.gpus = {{"old driver", 0x10de, 0x2, api, kCard, VK_SUCCESS}};
    const auto check = blox7::graphics::CheckVulkanDevice("");
    Expect(check.found && check.reshade_api_version == api, "older than the loader: ReShade gets to know it");
    Expect(fake.instances.size() == 2 && fake.instances[1] == api, "older than the loader: tried as that");
  }
}

void Refused() {
  for (const VkResult result : {VK_ERROR_FEATURE_NOT_PRESENT, VK_ERROR_EXTENSION_NOT_PRESENT}) {
    Fake fake;
    f = &fake;
    fake.gpus = {{"poor card", 0x8086, 0x3, k14, kBuiltIn, result}};
    const auto check = blox7::graphics::CheckVulkanDevice("");
    Expect(check.found && check.reshade_api_version == 0, "refused: Vulkan stays, ReShade does not");
    Expect(fake.off_calls == 1 && Says(check, "ReShade needs more than this graphics driver has"), "refused: said so");
    Expect(fake.instances_alive == 1 && fake.devices_alive == 0, "refused: nothing left over");
  }
  Fake fake;
  f = &fake;
  fake.gpus = {{"card", 0x10de, 0x1, k14, kCard, VK_SUCCESS}};
  fake.second_instance = VK_ERROR_OUT_OF_HOST_MEMORY;
  const auto check = blox7::graphics::CheckVulkanDevice("");
  Expect(check.found && check.reshade_api_version == 0 && fake.off_calls == 1, "no second instance: off as well");
}

void SeveralGpus() {
  Fake fake;
  f = &fake;
  fake.gpus = {{"software", 0x1ae0, 0xc0de, k14, kCpu, VK_ERROR_FEATURE_NOT_PRESENT},
               {"card", 0x10de, 0x1, k14, kCard, VK_SUCCESS},
               {"poor card", 0x8086, 0x3, k12, kCard, VK_ERROR_FEATURE_NOT_PRESENT}};
  auto check = blox7::graphics::CheckVulkanDevice("");
  Expect(fake.tried == std::vector<int>{1} && check.reshade_api_version != 0, "the first one Roblox takes is tried");
  Fake picked = Fake();
  picked.gpus = fake.gpus;
  f = &picked;
  check = blox7::graphics::CheckVulkanDevice("8086:0003");
  Expect(picked.tried == std::vector<int>{2} && check.reshade_api_version == 0, "the picked one is tried");
  Fake none = Fake();
  none.gpus = {fake.gpus[0]};
  f = &none;
  check = blox7::graphics::CheckVulkanDevice("");
  Expect(!check.found && none.tried.empty() && none.instances_alive == 0, "no card at all: nothing tried or kept");
}

void Laptop() {
  const std::vector<Gpu> gpus = {{"built-in", 0x8086, 0x4, k12, kBuiltIn, VK_ERROR_FEATURE_NOT_PRESENT},
                                 {"card", 0x10de, 0x1, k13, kCard, VK_SUCCESS},
                                 {"second card", 0x10de, 0x5, k12, kCard, VK_ERROR_FEATURE_NOT_PRESENT}};
  Fake automatic;
  automatic.gpus = gpus;
  f = &automatic;
  auto check = blox7::graphics::CheckVulkanDevice("");
  Expect(automatic.tried == std::vector<int>{1} && check.reshade_api_version == k13,
         "built-in graphics listed first: the first card is tried, like Roblox takes it");
  Fake picked;
  picked.gpus = gpus;
  f = &picked;
  check = blox7::graphics::CheckVulkanDevice("8086:0004");
  Expect(picked.tried == std::vector<int>{0} && check.reshade_api_version == 0, "the built-in one picked: it is tried");
  Fake two;
  two.gpus = {gpus[0], {"other built-in", 0x1002, 0x6, k14, kBuiltIn, VK_SUCCESS}};
  f = &two;
  check = blox7::graphics::CheckVulkanDevice("");
  Expect(two.tried == std::vector<int>{0}, "no card: the first built-in one is tried");
}

}  // namespace

extern "C" PFN_vkGetInstanceProcAddr blox7_vulkan_loader(void) { return GetProc; }
extern "C" void blox7_vulkan_without_reshade(void) { ++f->off_calls; }

int main() {
  NoReShade();
  NewCard();
  OldApi();
  Refused();
  SeveralGpus();
  Laptop();
  std::printf("%s\n", g_failures == 0 ? "reshade check: all good" : "reshade check: FAILED");
  return g_failures == 0 ? 0 : 1;
}
