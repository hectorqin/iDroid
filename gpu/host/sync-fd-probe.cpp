// Does the driver export a binary semaphore's signal as a sync fd (VK_KHR_external_semaphore_fd),
// the way the display link would hand a finished frame to the app with no CPU wait? It makes a
// semaphore that exports SYNC_FD, signals it from a queue submit that follows a GPU copy, takes
// the fd with vkGetSemaphoreFdKHR, and polls the fd: it must not be readable before the GPU has
// finished and must become readable after.
//
//   VK_DRIVER_FILES=/path/freedreno.json sync-fd-probe /path/libvulkan.so.1
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <poll.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <vector>

#define STEP(...) do { printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
#define CHECK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { STEP("FAIL %s = %d", #call, r_); return 1; } } while (0)

int main(int argc, char** argv) {
  if (argc != 2) { fprintf(stderr, "usage: sync-fd-probe loader\n"); return 2; }
  void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
  auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  VkInstance instance;
  CHECK(reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"))(&ici, nullptr, &instance));
#define INST(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
  INST(vkEnumeratePhysicalDevices);
  INST(vkGetPhysicalDeviceQueueFamilyProperties);
  INST(vkGetPhysicalDeviceExternalSemaphoreProperties);
  INST(vkEnumerateDeviceExtensionProperties);
  INST(vkCreateDevice);
  INST(vkGetDeviceProcAddr);
  uint32_t n = 1;
  VkPhysicalDevice phys;
  vkEnumeratePhysicalDevices(instance, &n, &phys);

  vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr);
  std::vector<VkExtensionProperties> ext(n);
  vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, ext.data());
  auto has = [&](const char* name) { for (auto& e : ext) if (!strcmp(e.extensionName, name)) return true; return false; };
  STEP("VK_KHR_external_semaphore_fd=%s VK_KHR_external_semaphore=%s", has("VK_KHR_external_semaphore_fd") ? "yes" : "no",
       has("VK_KHR_external_semaphore") ? "yes" : "no");

  VkPhysicalDeviceExternalSemaphoreInfo qi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
  qi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
  VkExternalSemaphoreProperties qp = {VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
  vkGetPhysicalDeviceExternalSemaphoreProperties(phys, &qi, &qp);
  STEP("SYNC_FD: exportable=%d importable=%d compatible handle types %#x",
       !!(qp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT),
       !!(qp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT), qp.compatibleHandleTypes);
  if (!(qp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT)) {
    STEP("RESULT no: the driver does not export a semaphore as a sync fd");
    return 3;
  }

  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qf(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qf.data());
  uint32_t family = 0;
  while (family < qn && !(qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
  float prio = 1;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = family, qci.queueCount = 1, qci.pQueuePriorities = &prio;
  const char* exts[] = {"VK_KHR_external_semaphore", "VK_KHR_external_semaphore_fd"};
  VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  f13.synchronization2 = VK_TRUE;
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13};
  dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = 2, dci.ppEnabledExtensionNames = exts;
  VkDevice dev;
  CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
#define DEV(name) auto name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(dev, #name))
  DEV(vkCreateSemaphore);
  DEV(vkGetSemaphoreFdKHR);
  DEV(vkCreateBuffer);
  DEV(vkGetBufferMemoryRequirements);
  DEV(vkAllocateMemory);
  DEV(vkBindBufferMemory);
  DEV(vkGetDeviceQueue);
  DEV(vkCreateCommandPool);
  DEV(vkAllocateCommandBuffers);
  DEV(vkBeginCommandBuffer);
  DEV(vkEndCommandBuffer);
  DEV(vkCmdFillBuffer);
  DEV(vkQueueSubmit2);
  DEV(vkQueueWaitIdle);

  // A semaphore that exports its signal as a sync fd.
  VkExportSemaphoreCreateInfo esi = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
  esi.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
  VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &esi};
  VkSemaphore ready;
  CHECK(vkCreateSemaphore(dev, &sci, nullptr, &ready));

  // A GPU job that takes a while: filling 256 MiB, then a signal.
  const VkDeviceSize size = 256u << 20;
  VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = size, bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkBuffer buf;
  CHECK(vkCreateBuffer(dev, &bci, nullptr, &buf));
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(dev, buf, &req);
  VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mai.allocationSize = req.size, mai.memoryTypeIndex = __builtin_ctz(req.memoryTypeBits);
  VkDeviceMemory mem;
  CHECK(vkAllocateMemory(dev, &mai, nullptr, &mem));
  CHECK(vkBindBufferMemory(dev, buf, mem, 0));

  VkQueue queue;
  vkGetDeviceQueue(dev, family, 0, &queue);
  VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.queueFamilyIndex = family;
  VkCommandPool pool;
  CHECK(vkCreateCommandPool(dev, &pci, nullptr, &pool));
  VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cai.commandPool = pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
  VkCommandBuffer cb;
  CHECK(vkAllocateCommandBuffers(dev, &cai, &cb));
  VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  CHECK(vkBeginCommandBuffer(cb, &bi));
  for (int i = 0; i < 8; ++i) vkCmdFillBuffer(cb, buf, 0, size, 0x11111111u * (i + 1));
  CHECK(vkEndCommandBuffer(cb));

  VkCommandBufferSubmitInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
  cbi.commandBuffer = cb;
  VkSemaphoreSubmitInfo ssi = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  ssi.semaphore = ready, ssi.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  VkSubmitInfo2 si = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  si.commandBufferInfoCount = 1, si.pCommandBufferInfos = &cbi;
  si.signalSemaphoreInfoCount = 1, si.pSignalSemaphoreInfos = &ssi;
  CHECK(vkQueueSubmit2(queue, 1, &si, VK_NULL_HANDLE));

  // The fd, taken right after the submit as the host would.
  VkSemaphoreGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
  gi.semaphore = ready, gi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
  int fd = -1;
  CHECK(vkGetSemaphoreFdKHR(dev, &gi, &fd));
  STEP("sync fd = %d (-1 means already signalled)", fd);
  if (fd < 0) { STEP("RESULT inconclusive: the work had finished before the fd was taken"); return 5; }

  pollfd p = {fd, POLLIN, 0};
  int early = poll(&p, 1, 0);
  STEP("poll right after the submit: %s", early == 0 ? "not signalled yet (the GPU is still working)" : "already signalled");
  int late = poll(&p, 1, 5000);
  STEP("poll up to 5 s: %s", late > 0 ? "signalled" : "TIMED OUT");
  CHECK(vkQueueWaitIdle(queue));
  STEP(late > 0 ? "RESULT yes: the driver exports the frame's completion as a sync fd"
               : "RESULT no: the fd never signalled");
  return late > 0 ? 0 : 4;
}
