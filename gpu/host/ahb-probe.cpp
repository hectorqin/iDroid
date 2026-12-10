// Can the Vulkan driver the loader finds draw into an Android AHardwareBuffer?
// The display link (kernel/display_link.h) hands such buffers to SurfaceFlinger with no copy, but
// the packaged Turnip ICD has no VK_KHR_android_surface to get them from a swapchain. This asks
// the other way round: allocate the buffer here, import it as a VkImage, clear it on the GPU,
// and read the pixels back through the CPU mapping.
//
//   VK_DRIVER_FILES=/path/freedreno.json ahb-probe /path/libvulkan.so.1 [width height]
#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static bool listed(const std::vector<VkExtensionProperties>& e, const char* name) {
  for (const auto& x : e) if (!strcmp(x.extensionName, name)) return true;
  return false;
}

#define STEP(...) do { printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
#define CHECK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { STEP("FAIL %s = %d", #call, r_); return 1; } } while (0)

int main(int argc, char** argv) {
  if (argc != 2 && argc != 4) { fprintf(stderr, "usage: ahb-probe loader [width height]\n"); return 2; }
  const uint32_t width = argc == 4 ? atoi(argv[2]) : 1170, height = argc == 4 ? atoi(argv[3]) : 2532;
  void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
  auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
  if (!gipa) { fprintf(stderr, "no vkGetInstanceProcAddr\n"); return 1; }

  // 1. The buffer, as the display relay's AImageReader would make it: sampled by the compositor,
  // drawn by the GPU.
  AHardwareBuffer_Desc want = {};
  want.width = width, want.height = height, want.layers = 1;
  want.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
  want.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
               AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
  AHardwareBuffer* buffer = nullptr;
  int ar = AHardwareBuffer_allocate(&want, &buffer);
  if (ar != 0 || !buffer) { STEP("FAIL AHardwareBuffer_allocate = %d", ar); return 1; }
  AHardwareBuffer_Desc got = {};
  AHardwareBuffer_describe(buffer, &got);
  STEP("allocated %ux%u format %u stride %u usage %#llx", got.width, got.height, got.format, got.stride,
       static_cast<unsigned long long>(got.usage));

  // 2. The instance and device, with what the import needs.
  auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "iDroid AHB probe";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  VkInstance instance;
  CHECK(create_instance(&ici, nullptr, &instance));
#define INST(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
  INST(vkEnumeratePhysicalDevices);
  INST(vkGetPhysicalDeviceProperties);
  INST(vkGetPhysicalDeviceQueueFamilyProperties);
  INST(vkEnumerateDeviceExtensionProperties);
  INST(vkCreateDevice);
  INST(vkGetDeviceProcAddr);
  uint32_t n = 1;
  VkPhysicalDevice phys;
  if (vkEnumeratePhysicalDevices(instance, &n, &phys) < 0 || !n) { STEP("FAIL no physical device"); return 1; }
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(phys, &props);
  STEP("device: %s; Vulkan %u.%u.%u", props.deviceName, VK_VERSION_MAJOR(props.apiVersion),
       VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion));

  vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr);
  std::vector<VkExtensionProperties> ext(n);
  vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, ext.data());
  const char* need[] = {"VK_ANDROID_external_memory_android_hardware_buffer", "VK_KHR_external_memory",
                        "VK_KHR_dedicated_allocation", "VK_KHR_get_memory_requirements2",
                        "VK_KHR_sampler_ycbcr_conversion", "VK_KHR_maintenance1", "VK_KHR_bind_memory2",
                        "VK_EXT_queue_family_foreign"};
  std::vector<const char*> enable;
  for (auto name : need) {
    bool has = listed(ext, name);
    STEP("%s=%s", name, has ? "yes" : "no");
    if (has) enable.push_back(name);
  }
  for (auto name : {"VK_EXT_external_memory_dma_buf", "VK_KHR_external_memory_fd", "VK_KHR_external_semaphore_fd",
                    "VK_EXT_image_drm_format_modifier"})
    STEP("%s=%s", name, listed(ext, name) ? "yes" : "no");
  if (!listed(ext, need[0])) { STEP("RESULT no: the driver cannot import an AHardwareBuffer"); return 3; }

  uint32_t qn = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr);
  std::vector<VkQueueFamilyProperties> qf(qn);
  vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qf.data());
  uint32_t family = qn;
  for (uint32_t i = 0; i < qn && family == qn; ++i)
    if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) family = i;
  if (family == qn) { STEP("FAIL no graphics queue"); return 1; }
  float prio = 1;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = family, qci.queueCount = 1, qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = enable.size(), dci.ppEnabledExtensionNames = enable.data();
  VkDevice dev;
  CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
#define DEV(name) auto name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(dev, #name))
  DEV(vkGetAndroidHardwareBufferPropertiesANDROID);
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
  if (!vkGetAndroidHardwareBufferPropertiesANDROID) { STEP("FAIL no buffer properties entry point"); return 1; }

  // 3. What the driver says of this buffer.
  VkAndroidHardwareBufferFormatPropertiesANDROID fmt = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
  VkAndroidHardwareBufferPropertiesANDROID bp = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, &fmt};
  CHECK(vkGetAndroidHardwareBufferPropertiesANDROID(dev, buffer, &bp));
  STEP("buffer: vk format %d, external format %#llx, size %llu, memory types %#x, features %#x",
       fmt.format, static_cast<unsigned long long>(fmt.externalFormat),
       static_cast<unsigned long long>(bp.allocationSize), bp.memoryTypeBits, fmt.formatFeatures);
  if (fmt.format == VK_FORMAT_UNDEFINED) { STEP("RESULT no: the buffer needs an external format (YCbCr path)"); return 3; }

  // 4. The image on the buffer's memory.
  VkExternalMemoryImageCreateInfo emi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
  VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &emi};
  ii.imageType = VK_IMAGE_TYPE_2D, ii.format = fmt.format;
  ii.extent = {got.width, got.height, 1}, ii.mipLevels = 1, ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE, ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage image;
  VkResult r = vkCreateImage(dev, &ii, nullptr, &image);
  if (r != VK_SUCCESS) {  // storage may be refused; the display path needs only a copy or a draw
    STEP("vkCreateImage with storage = %d; trying without", r);
    ii.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
    CHECK(vkCreateImage(dev, &ii, nullptr, &image));
  } else {
    STEP("image usage includes storage: a compute pass could write it");
  }
  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(dev, image, &req);
  uint32_t bits = req.memoryTypeBits & bp.memoryTypeBits, type = 0;
  if (!bits) { STEP("FAIL image and buffer share no memory type (%#x vs %#x)", req.memoryTypeBits, bp.memoryTypeBits); return 1; }
  while (!(bits & (1u << type))) ++type;
  VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};
  imp.buffer = buffer;
  VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &imp};
  ded.image = image;
  VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ded};
  mai.allocationSize = bp.allocationSize, mai.memoryTypeIndex = type;
  VkDeviceMemory memory;
  CHECK(vkAllocateMemory(dev, &mai, nullptr, &memory));
  CHECK(vkBindImageMemory(dev, image, memory, 0));
  STEP("imported the buffer as an image (memory type %u)", type);

  // 5. The GPU clears it.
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
  // Hand the image back to the world outside Vulkan, as a presented frame is.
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

  // 6. What the CPU finds in the buffer.
  void* map = nullptr;
  ar = AHardwareBuffer_lock(buffer, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr, &map);
  if (ar != 0 || !map) { STEP("FAIL AHardwareBuffer_lock = %d", ar); return 1; }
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
  const uint8_t* p0 = px;
  STEP("first pixel %u %u %u %u; %zu of %zu sampled pixels differ", p0[0], p0[1], p0[2], p0[3], bad, total);
  AHardwareBuffer_unlock(buffer, nullptr);
  STEP(bad == 0 ? "RESULT yes: the driver draws into an AHardwareBuffer" : "RESULT no: the pixels did not arrive");
  return bad == 0 ? 0 : 4;
}
