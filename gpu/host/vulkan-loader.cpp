// App-local Vulkan loader for Turnip. AdrenoTools isolates the Android loader;
// the KHR calibrated-timestamp promotion also serves consumers using its EXT names.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <adrenotools/driver.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {
std::once_flag once;
PFN_vkGetInstanceProcAddr entry;
PFN_vkGetDeviceProcAddr device_entry;
PFN_vkEnumerateDeviceExtensionProperties enumerate_extensions;
PFN_vkCreateDevice create_device;

void load() {
  Dl_info own{};
  if (!dladdr(reinterpret_cast<void*>(&load), &own) || !own.dli_fname) return;
  std::string dir(own.dli_fname);
  auto slash = dir.rfind('/');
  if (slash == std::string::npos) return;
  dir.resize(slash + 1);
  void* handle = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL,
      ADRENOTOOLS_DRIVER_CUSTOM, nullptr, dir.c_str(), dir.c_str(),
      "libidroidturnip.so", nullptr, nullptr);
  if (handle) entry = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr"));
  if (!entry) fprintf(stderr, "idroid-vulkan: cannot load app-local Turnip\n");
}

bool promoted(VkPhysicalDevice physical) {
  uint32_t n = 0;
  if (!enumerate_extensions || enumerate_extensions(physical, nullptr, &n, nullptr) != VK_SUCCESS) return false;
  std::vector<VkExtensionProperties> list(n);
  if (enumerate_extensions(physical, nullptr, &n, list.data()) != VK_SUCCESS) return false;
  bool khr = false, ext = false;
  for (uint32_t i = 0; i < n; ++i) {
    khr |= !strcmp(list[i].extensionName, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    ext |= !strcmp(list[i].extensionName, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  }
  return khr && !ext;
}

VkResult VKAPI_CALL extensions(VkPhysicalDevice physical, const char* layer,
                              uint32_t* count, VkExtensionProperties* out) {
  if (layer || !promoted(physical)) return enumerate_extensions(physical, layer, count, out);
  uint32_t n = 0;
  VkResult result = enumerate_extensions(physical, nullptr, &n, nullptr);
  if (result != VK_SUCCESS) return result;
  std::vector<VkExtensionProperties> list(n + 1);
  result = enumerate_extensions(physical, nullptr, &n, list.data());
  if (result != VK_SUCCESS) return result;
  strcpy(list[n].extensionName, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
  list[n].specVersion = VK_EXT_CALIBRATED_TIMESTAMPS_SPEC_VERSION;
  ++n;
  if (!out) { *count = n; return VK_SUCCESS; }
  uint32_t copied = *count < n ? *count : n;
  memcpy(out, list.data(), copied * sizeof(*out));
  *count = copied;
  return copied < n ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI_CALL create(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                          const VkAllocationCallbacks* allocator, VkDevice* device) {
  if (!promoted(physical)) return create_device(physical, info, allocator, device);
  VkDeviceCreateInfo copy = *info;
  std::vector<const char*> names;
  for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const char* name = info->ppEnabledExtensionNames[i];
    if (!strcmp(name, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME))
      name = VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    bool duplicate = false;
    for (const char* previous : names) duplicate |= !strcmp(name, previous);
    if (!duplicate) names.push_back(name);
  }
  copy.enabledExtensionCount = static_cast<uint32_t>(names.size());
  copy.ppEnabledExtensionNames = names.data();
  return create_device(physical, &copy, allocator, device);
}

PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char* name) {
  auto fn = device_entry(device, name);
  if (!fn && !strcmp(name, "vkGetCalibratedTimestampsEXT"))
    fn = device_entry(device, "vkGetCalibratedTimestampsKHR");
  return fn;
}
}  // namespace

extern "C" __attribute__((visibility("default")))
PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* name) {
  std::call_once(once, load);
  if (!entry || !name) return nullptr;
  auto fn = entry(instance, name);
  if (!instance) return fn;
  // Vulkan loader trampolines dispatch through their first handle, for all instances.
  if (!strcmp(name, "vkEnumerateDeviceExtensionProperties") && fn) {
    enumerate_extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(fn);
    return reinterpret_cast<PFN_vkVoidFunction>(&extensions);
  }
  if (!strcmp(name, "vkCreateDevice") && fn) {
    create_device = reinterpret_cast<PFN_vkCreateDevice>(fn);
    return reinterpret_cast<PFN_vkVoidFunction>(&create);
  }
  if (!strcmp(name, "vkGetDeviceProcAddr") && fn) {
    device_entry = reinterpret_cast<PFN_vkGetDeviceProcAddr>(fn);
    return reinterpret_cast<PFN_vkVoidFunction>(&device_proc);
  }
  if (!fn && !strcmp(name, "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"))
    return entry(instance, "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR");
  if (!fn && !strcmp(name, "vkGetCalibratedTimestampsEXT"))
    return entry(instance, "vkGetCalibratedTimestampsKHR");
  return fn;
}
