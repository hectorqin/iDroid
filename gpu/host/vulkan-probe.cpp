// Report the device selected by the system Vulkan loader or by a specified Vulkan loader.
// With the Khronos loader, VK_DRIVER_FILES selects a driver manifest for this process only.
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <vector>

static bool listed(const std::vector<VkExtensionProperties>& extensions, const char* name) {
  for (const auto& e : extensions) if (!strcmp(e.extensionName, name)) return true;
  return false;
}

int main(int argc, char** argv) {
  if (argc > 2) {
    fprintf(stderr, "usage: vulkan-probe [loader]\n");
    return 2;
  }
  void* lib = dlopen(argc == 2 ? argv[1] : "libvulkan.so", RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
  auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
  if (!get) { fprintf(stderr, "no vkGetInstanceProcAddr\n"); return 1; }
  auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
  auto enumerate_extensions = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
      get(nullptr, "vkEnumerateInstanceExtensionProperties"));
  uint32_t n = 0;
  if (!create || !enumerate_extensions || enumerate_extensions(nullptr, &n, nullptr) != VK_SUCCESS) return 1;
  std::vector<VkExtensionProperties> instance_ext(n);
  if (enumerate_extensions(nullptr, &n, instance_ext.data()) != VK_SUCCESS) return 1;
  printf("VK_KHR_android_surface=%s\n", listed(instance_ext, "VK_KHR_android_surface") ? "yes" : "no");
  VkApplicationInfo app{};
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "iDroid Vulkan probe";
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  info.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  VkResult result = create(&info, nullptr, &instance);
  if (result != VK_SUCCESS) { fprintf(stderr, "vkCreateInstance: %d\n", result); return 1; }
  auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get(instance, "vkEnumeratePhysicalDevices"));
  auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(get(instance, "vkGetPhysicalDeviceProperties"));
  auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get(instance, "vkGetPhysicalDeviceFeatures2"));
  auto extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(get(instance, "vkEnumerateDeviceExtensionProperties"));
  auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(get(instance, "vkDestroyInstance"));
  if (!enumerate || !properties || !features || !extensions || !destroy) return 1;
  uint32_t count = 0;
  result = enumerate(instance, &count, nullptr);
  if (result != VK_SUCCESS || !count) {
    fprintf(stderr, "vkEnumeratePhysicalDevices: %d, count %u\n", result, count);
    return 1;
  }
  std::vector<VkPhysicalDevice> devices(count);
  if (enumerate(instance, &count, devices.data()) != VK_SUCCESS) return 1;
  for (uint32_t i = 0; i < count; ++i) {
    VkPhysicalDeviceProperties p{};
    properties(devices[i], &p);
    printf("device: %s; Vulkan %u.%u.%u; driver %#x\n", p.deviceName,
           VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.driverVersion);
    if (p.apiVersion < VK_API_VERSION_1_3) { printf("below runtime minimum (Vulkan 1.3)\n"); continue; }
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceFeatures2 f{};
    f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f.pNext = &f12;
    features(devices[i], &f);
    printf("shaderInt64=%u shaderTessellationAndGeometryPointSize=%u shaderOutputLayer=%u "
           "shaderOutputViewportIndex=%u bufferDeviceAddress=%u storageBuffer8BitAccess=%u shaderInt8=%u\n",
           f.features.shaderInt64, f.features.shaderTessellationAndGeometryPointSize, f12.shaderOutputLayer,
           f12.shaderOutputViewportIndex, f12.bufferDeviceAddress, f12.storageBuffer8BitAccess, f12.shaderInt8);
    n = 0;
    if (extensions(devices[i], nullptr, &n, nullptr) != VK_SUCCESS) return 1;
    std::vector<VkExtensionProperties> ext(n);
    if (extensions(devices[i], nullptr, &n, ext.data()) != VK_SUCCESS) return 1;
    for (auto name : {"VK_EXT_calibrated_timestamps", "VK_KHR_calibrated_timestamps", "VK_EXT_robustness2",
                      "VK_EXT_line_rasterization", "VK_KHR_swapchain", "VK_EXT_attachment_feedback_loop_layout"})
      printf("%s=%s\n", name, listed(ext, name) ? "yes" : "no");
  }
  destroy(instance, nullptr);
  dlclose(lib);
  return 0;
}
