#include "blox7/graphics/roblox_renderer_checks.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

extern "C" PFN_vkGetInstanceProcAddr blox7_vulkan_loader(void);
extern "C" void blox7_vulkan_without_reshade(void);

namespace blox7 {
namespace graphics {
namespace {

__attribute__((format(printf, 2, 3))) void Note(std::string* log,
                                                const char* format, ...) {
  char line[512];
  va_list args;
  va_start(args, format);
  std::vsnprintf(line, sizeof line, format, args);
  va_end(args);
  *log += line;
}

std::optional<std::uint32_t> DrawingQueueFamily(
    PFN_vkGetPhysicalDeviceQueueFamilyProperties queues_of,
    VkPhysicalDevice device) {
  std::uint32_t count = 0;
  queues_of(device, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  queues_of(device, &count, families.data());
  for (std::uint32_t i = 0; i < count; ++i) {
    if (families[i].queueCount != 0 &&
        (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0) {
      return i;
    }
  }
  return std::nullopt;
}

void DriverVersion(const VkPhysicalDeviceProperties& device, char* out,
                   std::size_t size) {
  const std::uint32_t version = device.driverVersion;
  if (device.vendorID == 0x10de) {
    std::snprintf(out, size, "%u.%02u", version >> 22,
                  (version >> 14) & 0xffU);
  } else if (device.vendorID == 0x8086) {
    std::snprintf(out, size, "%u.%u", version >> 14, version & 0x3fffU);
  } else {
    std::snprintf(out, size, "%u.%u.%u", VK_API_VERSION_MAJOR(version),
                  VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));
  }
}

VkResult MakeInstance(PFN_vkGetInstanceProcAddr get_proc,
                      std::uint32_t api_version, VkInstance* instance) {
  const auto create = reinterpret_cast<PFN_vkCreateInstance>(
      get_proc(VK_NULL_HANDLE, "vkCreateInstance"));
  if (create == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  VkApplicationInfo application{};
  application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  application.apiVersion = api_version;
  static const char* const kSurfaceExtensions[] = {"VK_KHR_surface",
                                                   "VK_KHR_win32_surface"};
  VkInstanceCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  info.pApplicationInfo = &application;
  info.enabledExtensionCount = 2;
  info.ppEnabledExtensionNames = kSurfaceExtensions;
  return create(&info, nullptr, instance);
}

void DestroyInstance(PFN_vkGetInstanceProcAddr get_proc, VkInstance instance) {
  const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
      get_proc(instance, "vkDestroyInstance"));
  if (destroy != nullptr) {
    destroy(instance, nullptr);
  }
}

std::vector<VkPhysicalDevice> Devices(PFN_vkGetInstanceProcAddr get_proc,
                                      VkInstance instance) {
  const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
      get_proc(instance, "vkEnumeratePhysicalDevices"));
  std::uint32_t count = 0;
  if (enumerate == nullptr ||
      enumerate(instance, &count, nullptr) != VK_SUCCESS) {
    return {};
  }
  std::vector<VkPhysicalDevice> devices(count);
  if (count != 0 && enumerate(instance, &count, devices.data()) < VK_SUCCESS) {
    return {};
  }
  devices.resize(count);
  return devices;
}

struct RobloxDevice {
  std::size_t index = 0;
  std::uint32_t api_version = 0;
};

std::optional<RobloxDevice> DeviceRobloxPicks(
    PFN_vkGetInstanceProcAddr get_proc, VkInstance instance,
    const std::string& picked, std::string* log) {
  const auto properties_of =
      reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
          get_proc(instance, "vkGetPhysicalDeviceProperties"));
  const auto queues_of =
      reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
          get_proc(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
  if (properties_of == nullptr || queues_of == nullptr) {
    return std::nullopt;
  }
  const std::vector<VkPhysicalDevice> devices = Devices(get_proc, instance);
  if (devices.empty()) {
    Note(log, "  [vulkan] the Vulkan loader lists no devices\n");
    return std::nullopt;
  }

  unsigned picked_vendor = 0;
  unsigned picked_device = 0;
  const bool has_pick = std::sscanf(picked.c_str(), "%x:%x", &picked_vendor,
                                    &picked_device) == 2 &&
                        picked_vendor != 0;
  std::vector<VkPhysicalDeviceProperties> properties(devices.size());
  bool pick_present = false;
  for (std::size_t i = 0; i < devices.size(); ++i) {
    properties_of(devices[i], &properties[i]);
    pick_present |= has_pick && properties[i].vendorID == picked_vendor &&
                    properties[i].deviceID == picked_device;
  }

  std::optional<RobloxDevice> found;
  bool found_discrete = false;
  for (std::size_t i = 0; i < devices.size(); ++i) {
    const VkPhysicalDeviceProperties& device = properties[i];
    const bool hidden = pick_present && (device.vendorID != picked_vendor ||
                                         device.deviceID != picked_device);
    const bool cpu = device.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    const bool draws =
        DrawingQueueFamily(queues_of, devices[i]).has_value();
    char driver[32];
    DriverVersion(device, driver, sizeof driver);
    Note(log, "  [vulkan] device %s (%04x:%04x) driver %s%s\n",
         device.deviceName, device.vendorID, device.deviceID, driver,
         hidden ? ": not the picked gpu"
         : cpu  ? ": a CPU device, Roblox skips those"
         : !draws ? ": no queue that draws"
                  : "");
    const bool discrete =
        device.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    if (!hidden && !cpu && draws && (!found || (discrete && !found_discrete))) {
      found = RobloxDevice{i, device.apiVersion};
      found_discrete = discrete;
    }
  }
  return found;
}

bool ReShadeLoaded(PFN_vkGetInstanceProcAddr get_proc, VkInstance instance) {
  auto tools = reinterpret_cast<PFN_vkGetPhysicalDeviceToolProperties>(
      get_proc(instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
  if (tools == nullptr) {
    tools = reinterpret_cast<PFN_vkGetPhysicalDeviceToolProperties>(
        get_proc(instance, "vkGetPhysicalDeviceToolProperties"));
  }
  const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
      get_proc(instance, "vkEnumeratePhysicalDevices"));
  if (tools == nullptr || enumerate == nullptr) {
    return false;
  }
  std::uint32_t count = 1;
  VkPhysicalDevice device = VK_NULL_HANDLE;
  if (enumerate(instance, &count, &device) < VK_SUCCESS ||
      device == VK_NULL_HANDLE) {
    return false;
  }
  std::uint32_t tool_count = 0;
  if (tools(device, &tool_count, nullptr) != VK_SUCCESS || tool_count == 0) {
    return false;
  }
  std::vector<VkPhysicalDeviceToolProperties> loaded(tool_count);
  for (VkPhysicalDeviceToolProperties& tool : loaded) {
    tool.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TOOL_PROPERTIES;
  }
  if (tools(device, &tool_count, loaded.data()) < VK_SUCCESS) {
    return false;
  }
  loaded.resize(tool_count);
  return std::any_of(loaded.begin(), loaded.end(),
                     [](const VkPhysicalDeviceToolProperties& tool) {
                       return std::strcmp(tool.layer, "VK_LAYER_reshade") == 0;
                     });
}

VkResult TryDevice(PFN_vkGetInstanceProcAddr get_proc,
                   std::uint32_t api_version, std::size_t index) {
  VkInstance instance = VK_NULL_HANDLE;
  VkResult result = MakeInstance(get_proc, api_version, &instance);
  if (result != VK_SUCCESS) {
    return result;
  }
  const auto queues_of =
      reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
          get_proc(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
  const auto create = reinterpret_cast<PFN_vkCreateDevice>(
      get_proc(instance, "vkCreateDevice"));
  const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
      get_proc(instance, "vkDestroyDevice"));
  const std::vector<VkPhysicalDevice> devices = Devices(get_proc, instance);
  const std::optional<std::uint32_t> family =
      queues_of != nullptr && index < devices.size()
          ? DrawingQueueFamily(queues_of, devices[index])
          : std::nullopt;
  result = VK_ERROR_INITIALIZATION_FAILED;
  if (family && create != nullptr && destroy != nullptr) {
    const float priority = 1.0F;
    VkDeviceQueueCreateInfo queue{};
    queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue.queueFamilyIndex = *family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char* const swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &swapchain;
    VkDevice device = VK_NULL_HANDLE;
    result = create(devices[index], &info, nullptr, &device);
    if (result == VK_SUCCESS) {
      destroy(device, nullptr);
    }
  }
  DestroyInstance(get_proc, instance);
  return result;
}

}  // namespace

bool RobloxAcceptsGlesVersion(const char* gl_version) {
  return gl_version != nullptr &&
         std::strncmp(gl_version, "OpenGL ES ", 10) == 0 &&
         gl_version[10] > '2';
}

VulkanDeviceCheck CheckVulkanDevice(std::string picked_device) {
  VulkanDeviceCheck check;
  const PFN_vkGetInstanceProcAddr get_proc = blox7_vulkan_loader();
  if (get_proc == nullptr) {
    Note(&check.log, "  [vulkan] no Vulkan loader (vulkan-1.dll)\n");
    return check;
  }
  const auto instance_version =
      reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
          get_proc(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
  std::uint32_t host_api = VK_API_VERSION_1_0;
  if (instance_version == nullptr ||
      instance_version(&host_api) != VK_SUCCESS) {
    host_api = VK_API_VERSION_1_0;
  }
  VkInstance instance = VK_NULL_HANDLE;
  if (MakeInstance(get_proc,
                   host_api >= VK_API_VERSION_1_2 ? VK_API_VERSION_1_2
                                                  : VK_API_VERSION_1_0,
                   &instance) != VK_SUCCESS) {
    Note(&check.log, "  [vulkan] the Vulkan loader cannot make an instance\n");
    return check;
  }
  const std::optional<RobloxDevice> device =
      DeviceRobloxPicks(get_proc, instance, picked_device, &check.log);
  check.found = device.has_value();
  if (!check.found) {
    DestroyInstance(get_proc, instance);
    return check;
  }
  if (!ReShadeLoaded(get_proc, instance)) {
    return check;
  }
  const std::uint32_t api_version = std::min(host_api, device->api_version);
  const VkResult result = TryDevice(get_proc, api_version, device->index);
  if (result == VK_SUCCESS) {
    check.reshade_api_version = api_version;
    return check;
  }
  blox7_vulkan_without_reshade();
  Note(&check.log,
       "  [vulkan] ReShade needs more than this graphics driver has "
       "(result=%d), Roblox runs without it\n",
       static_cast<int>(result));
  return check;
}

}  // namespace graphics
}  // namespace blox7
