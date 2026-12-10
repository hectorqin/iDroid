// Can a driver without VK_ANDROID_external_memory_android_hardware_buffer (the packaged Turnip)
// draw into an AHardwareBuffer by way of its dma-buf?
//   1. are the private entry points that expose a buffer's native handle there for this process;
//   2. what is in the handle (the dma-buf fds);
//   3. does the driver import such an fd as an image, and do the CPU's pixels show the GPU's clear.
//
//   VK_DRIVER_FILES=/path/freedreno.json ahb-dmabuf-probe /path/libvulkan.so.1
#include <vulkan/vulkan.h>
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

struct NativeHandle { int version, numFds, numInts, data[0]; };

static bool listed(const std::vector<VkExtensionProperties>& e, const char* name) {
  for (const auto& x : e) if (!strcmp(x.extensionName, name)) return true;
  return false;
}

#define STEP(...) do { printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
#define CHECK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { STEP("FAIL %s = %d", #call, r_); return 1; } } while (0)

int main(int argc, char** argv) {
  if (argc != 2) { fprintf(stderr, "usage: ahb-dmabuf-probe loader\n"); return 2; }
  const uint32_t width = 1170, height = 2532;

  // 1. The private entry points.
  using GetHandle = const NativeHandle* (*)(const AHardwareBuffer*);
  GetHandle get_handle = nullptr;
  for (const char* lib : {"libnativewindow.so", "libandroid.so", "libui.so"}) {
    void* h = dlopen(lib, RTLD_NOW);
    void* s = h ? dlsym(h, "AHardwareBuffer_getNativeHandle") : nullptr;
    STEP("%s: dlopen %s, AHardwareBuffer_getNativeHandle %s", lib, h ? "ok" : "no", s ? "found" : "missing");
    if (s && !get_handle) get_handle = reinterpret_cast<GetHandle>(s);
  }
  if (!get_handle) { STEP("RESULT no: the native handle is not reachable"); return 3; }

  // 2. A buffer and what its handle holds.
  AHardwareBuffer_Desc want = {};
  want.width = width, want.height = height, want.layers = 1;
  want.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
  want.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
               AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
  AHardwareBuffer* buffer = nullptr;
  if (AHardwareBuffer_allocate(&want, &buffer) != 0 || !buffer) { STEP("FAIL allocate"); return 1; }
  AHardwareBuffer_Desc got = {};
  AHardwareBuffer_describe(buffer, &got);
  const NativeHandle* nh = get_handle(buffer);
  if (!nh) { STEP("RESULT no: getNativeHandle returned null"); return 3; }
  STEP("handle: version %d, %d fds, %d ints; stride %u pixels", nh->version, nh->numFds, nh->numInts, got.stride);
  for (int i = 0; i < nh->numInts; ++i) STEP("  int[%d] = %#x", i, nh->data[nh->numFds + i]);
  if (nh->numFds < 1) { STEP("RESULT no: the handle has no fd"); return 3; }
  struct stat st;
  fstat(nh->data[0], &st);
  STEP("fd %d: size %lld, mode %o", nh->data[0], static_cast<long long>(st.st_size), st.st_mode);

  // 3. The driver.
  void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
  auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
  auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  VkInstance instance;
  CHECK(create_instance(&ici, nullptr, &instance));
#define INST(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
  INST(vkEnumeratePhysicalDevices);
  INST(vkGetPhysicalDeviceQueueFamilyProperties);
  INST(vkEnumerateDeviceExtensionProperties);
  INST(vkGetPhysicalDeviceFormatProperties2);
  INST(vkCreateDevice);
  INST(vkGetDeviceProcAddr);
  uint32_t n = 1;
  VkPhysicalDevice phys;
  if (vkEnumeratePhysicalDevices(instance, &n, &phys) < 0 || !n) { STEP("FAIL no device"); return 1; }

  vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr);
  std::vector<VkExtensionProperties> ext(n);
  vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, ext.data());
  std::vector<const char*> enable;
  for (auto name : {"VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                    "VK_EXT_image_drm_format_modifier", "VK_KHR_image_format_list", "VK_KHR_dedicated_allocation",
                    "VK_KHR_get_memory_requirements2", "VK_KHR_bind_memory2", "VK_KHR_maintenance1",
                    "VK_KHR_sampler_ycbcr_conversion", "VK_EXT_queue_family_foreign"}) {
    if (listed(ext, name)) enable.push_back(name);
    else STEP("missing %s", name);
  }

  // The modifiers the driver offers for RGBA8.
  VkDrmFormatModifierPropertiesListEXT list = {VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
  VkFormatProperties2 fp = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &list};
  vkGetPhysicalDeviceFormatProperties2(phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);
  std::vector<VkDrmFormatModifierPropertiesEXT> mods(list.drmFormatModifierCount);
  list.pDrmFormatModifierProperties = mods.data();
  vkGetPhysicalDeviceFormatProperties2(phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);
  for (auto& m : mods)
    STEP("modifier %#llx: %u planes, features %#x", static_cast<unsigned long long>(m.drmFormatModifier),
         m.drmFormatModifierPlaneCount, m.drmFormatModifierTilingFeatures);

  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qf(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qf.data());
  uint32_t family = qn;
  for (uint32_t i = 0; i < qn && family == qn; ++i)
    if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) family = i;
  float prio = 1;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = family, qci.queueCount = 1, qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = enable.size(), dci.ppEnabledExtensionNames = enable.data();
  VkDevice dev;
  CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
#define DEV(name) auto name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(dev, #name))
  DEV(vkGetMemoryFdPropertiesKHR);
  DEV(vkCreateImage);
  DEV(vkGetImageMemoryRequirements);
  DEV(vkAllocateMemory);
  DEV(vkBindImageMemory);
  DEV(vkGetDeviceQueue);
  DEV(vkCreateCommandPool);
  DEV(vkAllocateCommandBuffers);
  DEV(vkBeginCommandBuffer);
  DEV(vkEndCommandBuffer);
  DEV(vkCmdPipelineBarrier);
  DEV(vkCmdClearColorImage);
  DEV(vkQueueSubmit);
  DEV(vkQueueWaitIdle);

  // The fd's memory, as the driver sees it.
  const int fd = nh->data[0];
  VkMemoryFdPropertiesKHR fdp = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  VkResult r = vkGetMemoryFdPropertiesKHR(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fdp);
  STEP("vkGetMemoryFdPropertiesKHR = %d, memory types %#x", r, fdp.memoryTypeBits);
  if (r != VK_SUCCESS) { STEP("RESULT no: the driver does not take this fd as a dma-buf"); return 3; }

  // An image over it, laid out as linear first: a buffer the CPU reads often is made linear.
  const uint32_t pitch = got.stride * 4;
  VkSubresourceLayout plane = {};
  plane.offset = 0, plane.rowPitch = pitch, plane.size = static_cast<VkDeviceSize>(pitch) * height;
  VkImageDrmFormatModifierExplicitCreateInfoEXT drm = {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
  drm.drmFormatModifier = 0 /* DRM_FORMAT_MOD_LINEAR */, drm.drmFormatModifierPlaneCount = 1, drm.pPlaneLayouts = &plane;
  VkExternalMemoryImageCreateInfo emi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &drm};
  emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
  VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &emi};
  ii.imageType = VK_IMAGE_TYPE_2D, ii.format = VK_FORMAT_R8G8B8A8_UNORM;
  ii.extent = {got.width, got.height, 1}, ii.mipLevels = 1, ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
  ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE, ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image;
  r = vkCreateImage(dev, &ii, nullptr, &image);
  STEP("vkCreateImage (linear, pitch %u) = %d", pitch, r);
  if (r != VK_SUCCESS) { STEP("RESULT no: the driver refuses a linear dma-buf image of this layout"); return 3; }
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(dev, image, &req);
  uint32_t bits = req.memoryTypeBits & fdp.memoryTypeBits, type = 0;
  STEP("image needs %llu bytes, memory types %#x & %#x", static_cast<unsigned long long>(req.size), req.memoryTypeBits, fdp.memoryTypeBits);
  if (!bits) { STEP("FAIL no common memory type"); return 1; }
  while (!(bits & (1u << type))) ++type;
  VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
  imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, imp.fd = dup(fd);  // the driver owns the one it is given
  VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &imp};
  ded.image = image;
  VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ded};
  mai.allocationSize = req.size, mai.memoryTypeIndex = type;
  VkDeviceMemory memory;
  CHECK(vkAllocateMemory(dev, &mai, nullptr, &memory));
  CHECK(vkBindImageMemory(dev, image, memory, 0));
  STEP("imported the dma-buf as an image");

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
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  CHECK(vkBeginCommandBuffer(cb, &bi));
  VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image, b.subresourceRange = all;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  VkClearColorValue color = {{1.0f, 0.5f, 0.25f, 1.0f}};
  vkCmdClearColorImage(cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &all);
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = 0;
  b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  CHECK(vkEndCommandBuffer(cb));
  VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1, si.pCommandBuffers = &cb;
  CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
  CHECK(vkQueueWaitIdle(queue));
  STEP("the GPU cleared the image");

  void* map = nullptr;
  if (AHardwareBuffer_lock(buffer, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &map) != 0 || !map) { STEP("FAIL lock"); return 1; }
  const uint8_t* px = static_cast<const uint8_t*>(map);
  const uint8_t expect[4] = {255, 128, 64, 255};
  size_t bad = 0, total = 0;
  for (uint32_t y = 0; y < got.height; y += 17)
    for (uint32_t x = 0; x < got.width; x += 13) {
      const uint8_t* p = px + (static_cast<size_t>(y) * got.stride + x) * 4;
      bool same = true;
      for (int c = 0; c < 4; ++c) same = same && abs(int(p[c]) - int(expect[c])) <= 1;
      bad += !same, ++total;
    }
  STEP("first pixel %u %u %u %u; %zu of %zu sampled pixels differ", px[0], px[1], px[2], px[3], bad, total);
  AHardwareBuffer_unlock(buffer, nullptr);
  STEP(bad == 0 ? "RESULT yes: Turnip draws into an AHardwareBuffer by its dma-buf" : "RESULT no: the pixels did not arrive");
  return bad == 0 ? 0 : 4;
}
