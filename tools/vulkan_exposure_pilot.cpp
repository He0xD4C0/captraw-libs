// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Minimal Vulkan 1.1 compute functional pilot (not a production backend and
// not a performance/threshold claim). Built only when official vulkan/vulkan.h
// headers are available; no link-time Vulkan loader dependency (all functions
// resolved dynamically via vkGetInstanceProcAddr/vkGetDeviceProcAddr).
// Pipeline: one storage buffer of 4096 floats, one compute shader (embedded
// precompiled SPIR-V from tools/vulkan_exposure.comp), push-constant factor,
// host-coherent memory, pipeline barriers, fence wait, readback and CPU float
// reference comparison. Software devices are rejected unless --allow-software.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "vulkan_exposure_spv.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

namespace {

constexpr std::uint32_t kDefaultElementCount = 4096u;
constexpr std::uint32_t kMaxElementCount = 16'777'216u;
constexpr std::uint32_t kMaxIterations = 200u;
constexpr std::uint32_t kMinThresholdIterations = 20u;
constexpr std::uint32_t kMaxStages = 64u;
constexpr std::uint32_t kLocalSize = 64u;
constexpr float kFactor = 0.75f;
constexpr std::uint64_t kFenceTimeoutNs = 5'000'000'000ull;
constexpr double kRequiredSpeedup = 1.5;

void printUsage(std::ostream& out) {
    out << "usage: captraw_vulkan_exposure_pilot [--allow-software] [--json]\n"
           "       [--elements N] [--iterations N] [--stages N]\n"
           "       [--require-threshold] [--loader <explicit-loader-path>]\n"
           "       captraw_vulkan_exposure_pilot --help\n"
           "  --elements N          floats in the storage buffer (1..16777216, default 4096)\n"
           "  --iterations N        measured CPU/GPU samples (1..200, default 1)\n"
           "  --stages N            resident exposure passes per single upload/readback\n"
           "                        (1..64, default 1); GPU uses compute barriers\n"
           "  --require-threshold   require >=20 samples and P50+P95 speedup both >=1.5x;\n"
           "                        exits 8 when the threshold is not met\n";
}

bool parseUnsigned(const char* text, std::uint32_t& value) {
    if (text == nullptr || text[0] == '\0') return false;
    const std::size_t length = std::strlen(text);
    const auto parsed =
        std::from_chars(text, text + length, value, 10);
    return parsed.ec == std::errc() && parsed.ptr == text + length;
}

void* openLoader(std::string& name, const std::string& explicitPath) {
#if defined(_WIN32)
    if (!explicitPath.empty()) {
        HMODULE explicitHandle = LoadLibraryExA(
            explicitPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (explicitHandle == nullptr) return nullptr;
        name = explicitPath;
        return reinterpret_cast<void*>(explicitHandle);
    }
    HMODULE handle = LoadLibraryA("vulkan-1.dll");
    if (handle == nullptr) return nullptr;
    name = "vulkan-1.dll";
    return reinterpret_cast<void*>(handle);
#else
    if (!explicitPath.empty()) {
        void* explicitHandle = dlopen(explicitPath.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (explicitHandle == nullptr) return nullptr;
        name = explicitPath;
        return explicitHandle;
    }
    const char* candidates[] = {"libvulkan.so.1", "libvulkan.so",
                                "libMoltenVK.dylib", "libvulkan.dylib"};
    for (const char* candidate : candidates) {
        void* handle = dlopen(candidate, RTLD_NOW | RTLD_LOCAL);
        if (handle != nullptr) {
            name = candidate;
            return handle;
        }
    }
    return nullptr;
#endif
}

void closeLoader(void* loader) {
    if (loader == nullptr) return;
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(loader));
#else
    dlclose(loader);
#endif
}

void* loaderSymbol(void* loader, const char* name) {
#if defined(_WIN32)
    FARPROC procedure = GetProcAddress(static_cast<HMODULE>(loader), name);
    void* raw = nullptr;
    static_assert(sizeof(procedure) == sizeof(raw), "pointer size");
    std::memcpy(&raw, &procedure, sizeof(raw));
    return raw;
#else
    return dlsym(loader, name);
#endif
}

template <typename Fn>
bool assignFunction(void* raw, Fn& fn) {
    if (raw == nullptr) return false;
    static_assert(sizeof(fn) == sizeof(raw), "function pointer size");
    std::memcpy(&fn, &raw, sizeof(fn));
    return true;
}

template <typename Fn>
bool loadGlobal(void* loader, const char* name, Fn& fn) {
    return assignFunction(loaderSymbol(loader, name), fn);
}

template <typename Fn>
bool loadInstance(PFN_vkGetInstanceProcAddr getProc, VkInstance instance,
                  const char* name, Fn& fn) {
    return assignFunction(
        reinterpret_cast<void*>(getProc(instance, name)), fn);
}

template <typename Fn>
bool loadDevice(PFN_vkGetDeviceProcAddr getProc, VkDevice device,
                const char* name, Fn& fn) {
    return assignFunction(
        reinterpret_cast<void*>(getProc(device, name)), fn);
}

bool containsIgnoreCase(const std::string& text, const char* needle) {
    std::string lowered = text;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return lowered.find(needle) != std::string::npos;
}

std::string formatVersion(std::uint32_t version) {
    std::string result = std::to_string((version >> 22u) & 0x7Fu) + "." +
                         std::to_string((version >> 12u) & 0x3FFu) + "." +
                         std::to_string(version & 0xFFFu);
    return result;
}

std::string jsonEscape(const std::string& input) {
    std::string out;
    for (const unsigned char c : input) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20u) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

struct DeviceChoice {
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    std::uint32_t queueFamily = UINT32_MAX;
    bool software = false;
};

bool isSoftwareDevice(const VkPhysicalDeviceProperties& properties) {
    const std::string name(properties.deviceName);
    return properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ||
           containsIgnoreCase(name, "llvmpipe") ||
           containsIgnoreCase(name, "lavapipe") ||
           containsIgnoreCase(name, "swiftshader");
}

bool selectDevice(VkInstance instance, PFN_vkEnumeratePhysicalDevices enumerate,
                  PFN_vkGetPhysicalDeviceProperties getProperties,
                  PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueues,
                  bool allowSoftware, DeviceChoice& choice,
                  std::string& diagnostic) {
    std::uint32_t count = 0u;
    if (enumerate(instance, &count, nullptr) != VK_SUCCESS) {
        diagnostic = "vkEnumeratePhysicalDevices count query failed";
        return false;
    }
    std::vector<VkPhysicalDevice> devices(count);
    if (count != 0u &&
        enumerate(instance, &count, devices.data()) != VK_SUCCESS) {
        diagnostic = "vkEnumeratePhysicalDevices list query failed";
        return false;
    }
    devices.resize(count);
    bool foundSoftware = false;
    DeviceChoice softwareChoice;
    for (const VkPhysicalDevice physical : devices) {
        VkPhysicalDeviceProperties properties{};
        getProperties(physical, &properties);
        std::uint32_t familyCount = 0u;
        getQueues(physical, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        if (familyCount != 0u) {
            getQueues(physical, &familyCount, families.data());
            families.resize(familyCount);
        }
        std::uint32_t computeFamily = UINT32_MAX;
        for (std::uint32_t index = 0u; index < familyCount; ++index) {
            if ((families[index].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0u &&
                families[index].queueCount > 0u) {
                computeFamily = index;
                break;
            }
        }
        if (computeFamily == UINT32_MAX) continue;
        if (properties.apiVersion < VK_API_VERSION_1_1) continue;

        DeviceChoice candidate;
        candidate.physical = physical;
        candidate.properties = properties;
        candidate.queueFamily = computeFamily;
        candidate.software = isSoftwareDevice(properties);
        if (!candidate.software) {
            choice = candidate;
            return true;
        }
        if (!foundSoftware) {
            foundSoftware = true;
            softwareChoice = candidate;
        }
    }
    if (foundSoftware && allowSoftware) {
        choice = softwareChoice;
        return true;
    }
    diagnostic = foundSoftware
                      ? "only software Vulkan device found; pass --allow-software "
                        "for functional software testing (not hardware eligible)"
                      : "no Vulkan 1.1 compute-capable device found";
    return false;
}

std::uint32_t findHostCoherentMemoryType(
    const VkPhysicalDeviceMemoryProperties& memory,
    std::uint32_t typeBits, bool& coherent) {
    coherent = false;
    for (std::uint32_t index = 0u; index < memory.memoryTypeCount; ++index) {
        if ((typeBits & (1u << index)) == 0u) continue;
        const VkMemoryPropertyFlags flags =
            memory.memoryTypes[index].propertyFlags;
        if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0u &&
            (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0u) {
            coherent = true;
            return index;
        }
    }
    return UINT32_MAX;
}

struct PilotOptions {
    std::uint32_t elementCount = kDefaultElementCount;
    std::uint32_t iterations = 1u;
    std::uint32_t stages = 1u;
    bool requireThreshold = false;
};

struct PilotResult {
    bool ok = false;
    std::string error;
    std::uint64_t mismatches = 0u;
    double maxAbsoluteError = 0.0;
    double submitMilliseconds = 0.0;
    double cpuP50Milliseconds = 0.0;
    double cpuP95Milliseconds = 0.0;
    double gpuP50Milliseconds = 0.0;
    double gpuP95Milliseconds = 0.0;
    double speedupP50 = 0.0;
    double speedupP95 = 0.0;
    bool thresholdRequired = false;
    bool thresholdPassed = false;
    std::uint32_t elementCount = 0u;
    std::uint32_t iterations = 0u;
    std::uint32_t stages = 1u;
    std::uint32_t memoryType = UINT32_MAX;
    std::uint32_t queueFamily = UINT32_MAX;
    std::uint32_t spvWords = 0u;
};

double percentileMilliseconds(std::vector<double> samples, double fraction) {
    std::sort(samples.begin(), samples.end());
    const std::size_t rank = static_cast<std::size_t>(
        std::ceil(fraction * static_cast<double>(samples.size())));
    const std::size_t index =
        rank == 0u ? 0u : (std::min)(rank - 1u, samples.size() - 1u);
    return samples[index];
}

PilotResult runPilot(VkInstance instance, VkPhysicalDevice physical,
                     const DeviceChoice& choice,
                     PFN_vkGetInstanceProcAddr getInstanceProc,
                     PFN_vkGetPhysicalDeviceMemoryProperties getMemory,
                     const PilotOptions& options) {
    PilotResult result;
    result.queueFamily = choice.queueFamily;
    result.elementCount = options.elementCount;
    result.iterations = options.iterations;
    result.stages = options.stages;
    result.thresholdRequired = options.requireThreshold;
    result.spvWords = static_cast<std::uint32_t>(
        sizeof(captraw_vk_pilot::kExposureSpv) / sizeof(std::uint32_t));
    PFN_vkCreateDevice createDevice = nullptr;
    if (!loadInstance(getInstanceProc, instance, "vkCreateDevice",
                      createDevice)) {
        result.error = "vkCreateDevice unavailable";
        return result;
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = choice.queueFamily;
    queueInfo.queueCount = 1u;
    queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1u;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    VkDevice device = VK_NULL_HANDLE;
    if (createDevice(physical, &deviceInfo, nullptr, &device) != VK_SUCCESS) {
        result.error = "vkCreateDevice failed";
        return result;
    }
    PFN_vkGetDeviceProcAddr getDeviceProc = nullptr;
    if (!loadInstance(getInstanceProc, instance, "vkGetDeviceProcAddr",
                      getDeviceProc)) {
        result.error = "vkGetDeviceProcAddr unavailable";
        return result;
    }

    PFN_vkDestroyDevice destroyDevice = nullptr;
    PFN_vkGetDeviceQueue getQueue = nullptr;
    PFN_vkCreateBuffer createBuffer = nullptr;
    PFN_vkDestroyBuffer destroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements getRequirements = nullptr;
    PFN_vkAllocateMemory allocateMemory = nullptr;
    PFN_vkFreeMemory freeMemory = nullptr;
    PFN_vkBindBufferMemory bindMemory = nullptr;
    PFN_vkMapMemory mapMemory = nullptr;
    PFN_vkUnmapMemory unmapMemory = nullptr;
    PFN_vkCreateShaderModule createShader = nullptr;
    PFN_vkDestroyShaderModule destroyShader = nullptr;
    PFN_vkCreateDescriptorSetLayout createSetLayout = nullptr;
    PFN_vkDestroyDescriptorSetLayout destroySetLayout = nullptr;
    PFN_vkCreatePipelineLayout createPipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout destroyPipelineLayout = nullptr;
    PFN_vkCreateComputePipelines createPipeline = nullptr;
    PFN_vkDestroyPipeline destroyPipeline = nullptr;
    PFN_vkCreateDescriptorPool createDescriptorPool = nullptr;
    PFN_vkDestroyDescriptorPool destroyDescriptorPool = nullptr;
    PFN_vkAllocateDescriptorSets allocateDescriptorSets = nullptr;
    PFN_vkUpdateDescriptorSets updateDescriptorSets = nullptr;
    PFN_vkCreateCommandPool createCommandPool = nullptr;
    PFN_vkDestroyCommandPool destroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers allocateCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer beginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer endCommandBuffer = nullptr;
    PFN_vkCmdBindPipeline cmdBindPipeline = nullptr;
    PFN_vkCmdBindDescriptorSets cmdBindDescriptorSets = nullptr;
    PFN_vkCmdPushConstants cmdPushConstants = nullptr;
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier = nullptr;
    PFN_vkCmdDispatch cmdDispatch = nullptr;
    PFN_vkCreateFence createFence = nullptr;
    PFN_vkDestroyFence destroyFence = nullptr;
    PFN_vkQueueSubmit queueSubmit = nullptr;
    PFN_vkWaitForFences waitForFences = nullptr;
    PFN_vkResetFences resetFences = nullptr;
    PFN_vkDeviceWaitIdle waitIdle = nullptr;
    const bool loaded =
        loadDevice(getDeviceProc, device, "vkDestroyDevice", destroyDevice) &&
        loadDevice(getDeviceProc, device, "vkGetDeviceQueue", getQueue) &&
        loadDevice(getDeviceProc, device, "vkCreateBuffer", createBuffer) &&
        loadDevice(getDeviceProc, device, "vkDestroyBuffer", destroyBuffer) &&
        loadDevice(getDeviceProc, device, "vkGetBufferMemoryRequirements",
                   getRequirements) &&
        loadDevice(getDeviceProc, device, "vkAllocateMemory", allocateMemory) &&
        loadDevice(getDeviceProc, device, "vkFreeMemory", freeMemory) &&
        loadDevice(getDeviceProc, device, "vkBindBufferMemory", bindMemory) &&
        loadDevice(getDeviceProc, device, "vkMapMemory", mapMemory) &&
        loadDevice(getDeviceProc, device, "vkUnmapMemory", unmapMemory) &&
        loadDevice(getDeviceProc, device, "vkCreateShaderModule", createShader) &&
        loadDevice(getDeviceProc, device, "vkDestroyShaderModule", destroyShader) &&
        loadDevice(getDeviceProc, device, "vkCreateDescriptorSetLayout",
                   createSetLayout) &&
        loadDevice(getDeviceProc, device, "vkDestroyDescriptorSetLayout",
                   destroySetLayout) &&
        loadDevice(getDeviceProc, device, "vkCreatePipelineLayout",
                   createPipelineLayout) &&
        loadDevice(getDeviceProc, device, "vkDestroyPipelineLayout",
                   destroyPipelineLayout) &&
        loadDevice(getDeviceProc, device, "vkCreateComputePipelines",
                   createPipeline) &&
        loadDevice(getDeviceProc, device, "vkDestroyPipeline", destroyPipeline) &&
        loadDevice(getDeviceProc, device, "vkCreateDescriptorPool",
                   createDescriptorPool) &&
        loadDevice(getDeviceProc, device, "vkDestroyDescriptorPool",
                   destroyDescriptorPool) &&
        loadDevice(getDeviceProc, device, "vkAllocateDescriptorSets",
                   allocateDescriptorSets) &&
        loadDevice(getDeviceProc, device, "vkUpdateDescriptorSets",
                   updateDescriptorSets) &&
        loadDevice(getDeviceProc, device, "vkCreateCommandPool",
                   createCommandPool) &&
        loadDevice(getDeviceProc, device, "vkDestroyCommandPool",
                   destroyCommandPool) &&
        loadDevice(getDeviceProc, device, "vkAllocateCommandBuffers",
                   allocateCommandBuffers) &&
        loadDevice(getDeviceProc, device, "vkBeginCommandBuffer",
                   beginCommandBuffer) &&
        loadDevice(getDeviceProc, device, "vkEndCommandBuffer", endCommandBuffer) &&
        loadDevice(getDeviceProc, device, "vkCmdBindPipeline", cmdBindPipeline) &&
        loadDevice(getDeviceProc, device, "vkCmdBindDescriptorSets",
                   cmdBindDescriptorSets) &&
        loadDevice(getDeviceProc, device, "vkCmdPushConstants", cmdPushConstants) &&
        loadDevice(getDeviceProc, device, "vkCmdPipelineBarrier",
                   cmdPipelineBarrier) &&
        loadDevice(getDeviceProc, device, "vkCmdDispatch", cmdDispatch) &&
        loadDevice(getDeviceProc, device, "vkCreateFence", createFence) &&
        loadDevice(getDeviceProc, device, "vkDestroyFence", destroyFence) &&
        loadDevice(getDeviceProc, device, "vkQueueSubmit", queueSubmit) &&
        loadDevice(getDeviceProc, device, "vkWaitForFences", waitForFences) &&
        loadDevice(getDeviceProc, device, "vkResetFences", resetFences) &&
        loadDevice(getDeviceProc, device, "vkDeviceWaitIdle", waitIdle);
    if (!loaded) {
        result.error = "required device entry point missing";
        destroyDevice(device, nullptr);
        return result;
    }
    VkQueue queue = VK_NULL_HANDLE;
    getQueue(device, choice.queueFamily, 0u, &queue);

    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkShaderModule shader = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    void* mapped = nullptr;
    auto cleanup = [&]() {
        if (mapped != nullptr && memory != VK_NULL_HANDLE) {
            unmapMemory(device, memory);
            mapped = nullptr;
        }
        if (fence != VK_NULL_HANDLE) destroyFence(device, fence, nullptr);
        if (commandPool != VK_NULL_HANDLE)
            destroyCommandPool(device, commandPool, nullptr);
        if (descriptorPool != VK_NULL_HANDLE)
            destroyDescriptorPool(device, descriptorPool, nullptr);
        if (pipeline != VK_NULL_HANDLE)
            destroyPipeline(device, pipeline, nullptr);
        if (pipelineLayout != VK_NULL_HANDLE)
            destroyPipelineLayout(device, pipelineLayout, nullptr);
        if (setLayout != VK_NULL_HANDLE)
            destroySetLayout(device, setLayout, nullptr);
        if (shader != VK_NULL_HANDLE)
            destroyShader(device, shader, nullptr);
        if (buffer != VK_NULL_HANDLE) destroyBuffer(device, buffer, nullptr);
        if (memory != VK_NULL_HANDLE) freeMemory(device, memory, nullptr);
        destroyDevice(device, nullptr);
    };
    auto fail = [&](const char* message) {
        result.error = message;
        waitIdle(device);
        cleanup();
        return result;
    };

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size =
        static_cast<VkDeviceSize>(options.elementCount) * sizeof(float);
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (createBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS) {
        return fail("vkCreateBuffer failed");
    }
    VkMemoryRequirements requirements{};
    getRequirements(device, buffer, &requirements);
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    getMemory(physical, &memoryProperties);
    bool coherent = false;
    const std::uint32_t memoryType = findHostCoherentMemoryType(
        memoryProperties, requirements.memoryTypeBits, coherent);
    if (memoryType == UINT32_MAX || !coherent) {
        return fail("no HOST_VISIBLE|HOST_COHERENT memory type for storage buffer");
    }
    result.memoryType = memoryType;
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType;
    if (allocateMemory(device, &allocation, nullptr, &memory) != VK_SUCCESS) {
        return fail("vkAllocateMemory failed");
    }
    if (bindMemory(device, buffer, memory, 0u) != VK_SUCCESS) {
        return fail("vkBindBufferMemory failed");
    }
    if (mapMemory(device, memory, 0u, VK_WHOLE_SIZE, 0u, &mapped) !=
            VK_SUCCESS ||
        mapped == nullptr) {
        return fail("vkMapMemory failed");
    }
    std::vector<float> input(options.elementCount);
    std::vector<float> reference(options.elementCount);
    std::vector<float> cpuOutput(options.elementCount, 0.0f);
    float* const deviceValues = static_cast<float*>(mapped);
    for (std::uint32_t i = 0u; i < options.elementCount; ++i) {
        const int raw = static_cast<int>((i * 37u + 11u) % 2001u) - 1000;
        input[i] = static_cast<float>(raw) * 0.125f;
        float expected = input[i];
        for (std::uint32_t stage = 0u; stage < options.stages; ++stage) {
            expected *= kFactor;
        }
        reference[i] = expected;
        deviceValues[i] = input[i];
    }
    // Host writes to coherent memory are made available to the compute shader
    // by the queue submission plus the explicit HOST->COMPUTE barrier below.

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0u;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    binding.descriptorCount = 1u;
    binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
    setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    setLayoutInfo.bindingCount = 1u;
    setLayoutInfo.pBindings = &binding;
    if (createSetLayout(device, &setLayoutInfo, nullptr, &setLayout) !=
        VK_SUCCESS) {
        return fail("vkCreateDescriptorSetLayout failed");
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.offset = 0u;
    pushRange.size = sizeof(float);
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1u;
    pipelineLayoutInfo.pSetLayouts = &setLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1u;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    if (createPipelineLayout(device, &pipelineLayoutInfo, nullptr,
                             &pipelineLayout) != VK_SUCCESS) {
        return fail("vkCreatePipelineLayout failed");
    }

    VkShaderModuleCreateInfo shaderInfo{};
    shaderInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shaderInfo.codeSize = sizeof(captraw_vk_pilot::kExposureSpv);
    shaderInfo.pCode = captraw_vk_pilot::kExposureSpv;
    if (createShader(device, &shaderInfo, nullptr, &shader) != VK_SUCCESS) {
        return fail("vkCreateShaderModule failed");
    }
    VkComputePipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage.sType =
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipelineInfo.stage.module = shader;
    pipelineInfo.stage.pName = "main";
    pipelineInfo.layout = pipelineLayout;
    if (createPipeline(device, VK_NULL_HANDLE, 1u, &pipelineInfo, nullptr,
                       &pipeline) != VK_SUCCESS) {
        return fail("vkCreateComputePipelines failed");
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = 1u;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 1u;
    poolInfo.poolSizeCount = 1u;
    poolInfo.pPoolSizes = &poolSize;
    if (createDescriptorPool(device, &poolInfo, nullptr, &descriptorPool) !=
        VK_SUCCESS) {
        return fail("vkCreateDescriptorPool failed");
    }
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo allocateSet{};
    allocateSet.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateSet.descriptorPool = descriptorPool;
    allocateSet.descriptorSetCount = 1u;
    allocateSet.pSetLayouts = &setLayout;
    if (allocateDescriptorSets(device, &allocateSet, &descriptorSet) !=
        VK_SUCCESS) {
        return fail("vkAllocateDescriptorSets failed");
    }
    VkDescriptorBufferInfo descriptorBuffer{};
    descriptorBuffer.buffer = buffer;
    descriptorBuffer.offset = 0u;
    descriptorBuffer.range = VK_WHOLE_SIZE;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = descriptorSet;
    write.dstBinding = 0u;
    write.descriptorCount = 1u;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &descriptorBuffer;
    updateDescriptorSets(device, 1u, &write, 0u, nullptr);

    VkCommandPoolCreateInfo commandPoolInfo{};
    commandPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    commandPoolInfo.queueFamilyIndex = choice.queueFamily;
    if (createCommandPool(device, &commandPoolInfo, nullptr, &commandPool) !=
        VK_SUCCESS) {
        return fail("vkCreateCommandPool failed");
    }
    VkCommandBufferAllocateInfo commandAllocate{};
    commandAllocate.sType =
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandAllocate.commandPool = commandPool;
    commandAllocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandAllocate.commandBufferCount = 1u;
    if (allocateCommandBuffers(device, &commandAllocate, &commandBuffer) !=
        VK_SUCCESS) {
        return fail("vkAllocateCommandBuffers failed");
    }
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    // No ONE_TIME_SUBMIT flag: the recorded buffer is resubmitted for each
    // measured iteration, always after the previous fence has signaled.
    beginInfo.flags = 0u;
    if (beginCommandBuffer(commandBuffer, &beginInfo) != VK_SUCCESS) {
        return fail("vkBeginCommandBuffer failed");
    }
    VkMemoryBarrier hostToCompute{};
    hostToCompute.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostToCompute.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    hostToCompute.dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    cmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_HOST_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0u, 1u,
                       &hostToCompute, 0u, nullptr, 0u, nullptr);
    cmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    cmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                          pipelineLayout, 0u, 1u, &descriptorSet, 0u, nullptr);
    cmdPushConstants(commandBuffer, pipelineLayout,
                     VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(float), &kFactor);
    const std::uint32_t groups =
        (options.elementCount + kLocalSize - 1u) / kLocalSize;
    for (std::uint32_t stage = 0u; stage < options.stages; ++stage) {
        if (stage != 0u) {
            VkMemoryBarrier computeToCompute{};
            computeToCompute.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            computeToCompute.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            computeToCompute.dstAccessMask =
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            cmdPipelineBarrier(commandBuffer,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0u, 1u,
                               &computeToCompute, 0u, nullptr, 0u, nullptr);
        }
        cmdDispatch(commandBuffer, groups, 1u, 1u);
    }
    VkMemoryBarrier computeToHost{};
    computeToHost.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    computeToHost.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    computeToHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    cmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT, 0u, 1u, &computeToHost,
                       0u, nullptr, 0u, nullptr);
    if (endCommandBuffer(commandBuffer) != VK_SUCCESS) {
        return fail("vkEndCommandBuffer failed");
    }
    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (createFence(device, &fenceInfo, nullptr, &fence) != VK_SUCCESS) {
        return fail("vkCreateFence failed");
    }
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1u;
    submit.pCommandBuffers = &commandBuffer;
    const auto start = std::chrono::steady_clock::now();
    if (queueSubmit(queue, 1u, &submit, fence) != VK_SUCCESS) {
        return fail("vkQueueSubmit failed");
    }
    const VkResult waitResult =
        waitForFences(device, 1u, &fence, VK_TRUE, kFenceTimeoutNs);
    const auto end = std::chrono::steady_clock::now();
    if (waitResult != VK_SUCCESS) {
        return fail(waitResult == VK_TIMEOUT ? "fence timeout"
                                              : "vkWaitForFences failed");
    }
    result.submitMilliseconds =
        std::chrono::duration<double, std::milli>(end - start).count();
    // The selected memory type is HOST_COHERENT, so no explicit invalidate is
    // required after the COMPUTE->HOST barrier and fence wait.
    for (std::uint32_t i = 0u; i < options.elementCount; ++i) {
        const float actual = deviceValues[i];
        const float expected = reference[i];
        const double error = std::fabs(static_cast<double>(actual) -
                                       static_cast<double>(expected));
        const double tolerance =
            1.0e-4 * (std::max)(1.0, std::fabs(static_cast<double>(expected)));
        if (!std::isfinite(actual) || error > tolerance) {
            ++result.mismatches;
        }
        result.maxAbsoluteError =
            (std::max)(result.maxAbsoluteError, error);
    }
    result.ok = result.mismatches == 0u;
    if (!result.ok) result.error = "GPU/CPU float comparison exceeded tolerance";

    if (result.ok) {
        const VkDeviceSize byteCount =
            static_cast<VkDeviceSize>(options.elementCount) * sizeof(float);
        std::vector<double> cpuSamples;
        std::vector<double> gpuSamples;
        cpuSamples.reserve(options.iterations);
        gpuSamples.reserve(options.iterations);
        for (std::uint32_t iteration = 0u;
             iteration < options.iterations && result.mismatches == 0u;
             ++iteration) {
            const auto gpuStart = std::chrono::steady_clock::now();
            if (resetFences(device, 1u, &fence) != VK_SUCCESS) {
                return fail("vkResetFences failed");
            }
            std::memcpy(deviceValues, input.data(),
                        static_cast<std::size_t>(byteCount));
            if (queueSubmit(queue, 1u, &submit, fence) != VK_SUCCESS) {
                return fail("vkQueueSubmit failed during benchmark");
            }
            const VkResult timedWait =
                waitForFences(device, 1u, &fence, VK_TRUE, kFenceTimeoutNs);
            const auto gpuEnd = std::chrono::steady_clock::now();
            if (timedWait != VK_SUCCESS) {
                return fail(timedWait == VK_TIMEOUT
                                ? "fence timeout during benchmark"
                                : "vkWaitForFences failed during benchmark");
            }
            gpuSamples.push_back(
                std::chrono::duration<double, std::milli>(gpuEnd - gpuStart)
                    .count());
            // Verification is outside the timed GPU end-to-end window
            // (upload -> submit -> fence wait/readback visible).
            for (std::uint32_t i = 0u; i < options.elementCount; ++i) {
                const float actual = deviceValues[i];
                const float expected = reference[i];
                const double error = std::fabs(
                    static_cast<double>(actual) - static_cast<double>(expected));
                if (!std::isfinite(actual) || error > 1.0e-6) {
                    ++result.mismatches;
                }
                result.maxAbsoluteError =
                    (std::max)(result.maxAbsoluteError, error);
            }
            if (result.mismatches != 0u) break;

            const auto cpuStart = std::chrono::steady_clock::now();
            for (std::uint32_t i = 0u; i < options.elementCount; ++i) {
                float value = input[i];
                for (std::uint32_t stage = 0u; stage < options.stages; ++stage) {
                    value *= kFactor;
                }
                cpuOutput[i] = value;
            }
            const auto cpuEnd = std::chrono::steady_clock::now();
            cpuSamples.push_back(
                std::chrono::duration<double, std::milli>(cpuEnd - cpuStart)
                    .count());
        }
        if (result.mismatches == 0u) {
            // Read back the CPU output after timing so its stores cannot be
            // discarded, and confirm the reference path itself is exact.
            for (std::uint32_t i = 0u; i < options.elementCount; ++i) {
                if (cpuOutput[i] != reference[i]) {
                    result.ok = false;
                    result.error = "CPU reference mismatch";
                    break;
                }
            }
        } else {
            result.ok = false;
            result.error =
                "GPU/CPU float comparison exceeded tolerance during benchmark";
        }
        if (result.ok && !cpuSamples.empty() && !gpuSamples.empty()) {
            result.cpuP50Milliseconds =
                percentileMilliseconds(cpuSamples, 0.50);
            result.cpuP95Milliseconds =
                percentileMilliseconds(cpuSamples, 0.95);
            result.gpuP50Milliseconds =
                percentileMilliseconds(gpuSamples, 0.50);
            result.gpuP95Milliseconds =
                percentileMilliseconds(gpuSamples, 0.95);
            if (result.gpuP50Milliseconds > 0.0 &&
                result.gpuP95Milliseconds > 0.0) {
                result.speedupP50 =
                    result.cpuP50Milliseconds / result.gpuP50Milliseconds;
                result.speedupP95 =
                    result.cpuP95Milliseconds / result.gpuP95Milliseconds;
                result.thresholdPassed =
                    result.speedupP50 >= kRequiredSpeedup &&
                    result.speedupP95 >= kRequiredSpeedup;
            }
        }
    }
    (void)waitIdle(device);
    cleanup();
    return result;
}

} // namespace

int main(int argc, char** argv) {
    bool allowSoftware = false;
    bool json = false;
    PilotOptions options;
    std::string explicitLoader;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout);
            return 0;
        }
        if (argument == "--allow-software") {
            allowSoftware = true;
            continue;
        }
        if (argument == "--json") {
            json = true;
            continue;
        }
        if (argument == "--elements" || argument == "--iterations" ||
            argument == "--stages") {
            std::uint32_t value = 0u;
            if (index + 1 >= argc || !parseUnsigned(argv[index + 1], value)) {
                printUsage(std::cerr);
                return 2;
            }
            ++index;
            if (argument == "--elements") {
                if (value < 1u || value > kMaxElementCount) {
                    std::cerr << "vulkan_exposure_pilot: --elements must be "
                                 "1..16777216\n";
                    return 2;
                }
                options.elementCount = value;
            } else if (argument == "--iterations") {
                if (value < 1u || value > kMaxIterations) {
                    std::cerr << "vulkan_exposure_pilot: --iterations must be "
                                 "1..200\n";
                    return 2;
                }
                options.iterations = value;
            } else {
                if (value < 1u || value > kMaxStages) {
                    std::cerr << "vulkan_exposure_pilot: --stages must be "
                                 "1..64\n";
                    return 2;
                }
                options.stages = value;
            }
            continue;
        }
        if (argument == "--require-threshold") {
            options.requireThreshold = true;
            continue;
        }
        if (argument == "--loader") {
            if (index + 1 >= argc || argv[index + 1] == nullptr ||
                argv[index + 1][0] == '\0') {
                printUsage(std::cerr);
                return 2;
            }
            explicitLoader = argv[++index];
            continue;
        }
        printUsage(std::cerr);
        return 2;
    }
    if (options.requireThreshold &&
        options.iterations < kMinThresholdIterations) {
        std::cerr << "vulkan_exposure_pilot: --require-threshold requires "
                     "--iterations >= 20\n";
        return 2;
    }
    std::string loaderName;
    void* const loader = openLoader(loaderName, explicitLoader);
    if (loader == nullptr) {
        std::cerr << "vulkan_exposure_pilot: Vulkan loader not found\n";
        return 3;
    }
    PFN_vkGetInstanceProcAddr getInstanceProc = nullptr;
    PFN_vkCreateInstance createInstance = nullptr;
    if (!loadGlobal(loader, "vkGetInstanceProcAddr", getInstanceProc) ||
        !loadGlobal(loader, "vkCreateInstance", createInstance)) {
        std::cerr << "vulkan_exposure_pilot: vkGetInstanceProcAddr/"
                     "vkCreateInstance unavailable\n";
        closeLoader(loader);
        return 3;
    }
    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "captraw-vulkan-exposure-pilot";
    appInfo.applicationVersion = 1u;
    appInfo.pEngineName = "CaptRAW";
    appInfo.engineVersion = 1u;
    appInfo.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo = &appInfo;
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult createResult =
        createInstance(&createInfo, nullptr, &instance);
    if (createResult != VK_SUCCESS || instance == VK_NULL_HANDLE) {
        std::cerr << "vulkan_exposure_pilot: vkCreateInstance failed ("
                  << createResult << ")\n";
        closeLoader(loader);
        return 6;
    }
    PFN_vkDestroyInstance destroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices enumerateDevices = nullptr;
    PFN_vkGetPhysicalDeviceProperties getProperties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties getQueues = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties getMemory = nullptr;
    if (!loadInstance(getInstanceProc, instance, "vkDestroyInstance",
                      destroyInstance) ||
        !loadInstance(getInstanceProc, instance, "vkEnumeratePhysicalDevices",
                      enumerateDevices) ||
        !loadInstance(getInstanceProc, instance,
                      "vkGetPhysicalDeviceProperties", getProperties) ||
        !loadInstance(getInstanceProc, instance,
                      "vkGetPhysicalDeviceQueueFamilyProperties", getQueues) ||
        !loadInstance(getInstanceProc, instance,
                      "vkGetPhysicalDeviceMemoryProperties", getMemory)) {
        std::cerr << "vulkan_exposure_pilot: instance entry points missing\n";
        destroyInstance(instance, nullptr);
        closeLoader(loader);
        return 3;
    }
    DeviceChoice choice;
    std::string diagnostic;
    if (!selectDevice(instance, enumerateDevices, getProperties, getQueues,
                      allowSoftware, choice, diagnostic)) {
        std::cerr << "vulkan_exposure_pilot: " << diagnostic << "\n";
        destroyInstance(instance, nullptr);
        closeLoader(loader);
        return 5;
    }
    const PilotResult result = runPilot(
        instance, choice.physical, choice, getInstanceProc, getMemory,
        options);
    const std::string deviceName(choice.properties.deviceName);
    if (json) {
        std::cout << "{\"loader\":\"" << jsonEscape(loaderName)
                  << "\",\"device\":\"" << jsonEscape(deviceName)
                  << "\",\"software\":" << (choice.software ? "true" : "false")
                  << ",\"apiVersion\":\""
                  << formatVersion(choice.properties.apiVersion)
                  << "\",\"queueFamily\":" << result.queueFamily
                  << ",\"memoryType\":" << result.memoryType
                  << ",\"spvWords\":" << result.spvWords
                  << ",\"elements\":" << result.elementCount
                  << ",\"iterations\":" << result.iterations
                  << ",\"stages\":" << result.stages
                  << ",\"mismatches\":" << result.mismatches
                  << ",\"maxAbsoluteError\":" << result.maxAbsoluteError
                  << ",\"submitMilliseconds\":" << result.submitMilliseconds
                  << ",\"cpuP50Milliseconds\":" << result.cpuP50Milliseconds
                  << ",\"cpuP95Milliseconds\":" << result.cpuP95Milliseconds
                  << ",\"gpuP50Milliseconds\":" << result.gpuP50Milliseconds
                  << ",\"gpuP95Milliseconds\":" << result.gpuP95Milliseconds
                  << ",\"speedupP50\":" << result.speedupP50
                  << ",\"speedupP95\":" << result.speedupP95
                  << ",\"requiredSpeedup\":" << kRequiredSpeedup
                  << ",\"thresholdRequired\":"
                  << (result.thresholdRequired ? "true" : "false")
                  << ",\"thresholdPassed\":"
                  << (result.thresholdPassed ? "true" : "false")
                  << ",\"ok\":" << (result.ok ? "true" : "false")
                  << ",\"error\":\"" << jsonEscape(result.error) << "\"}\n";
    } else {
        std::cout << "loader=" << loaderName << "\n"
                  << "device=" << deviceName << "\n"
                  << "deviceApi=" << formatVersion(choice.properties.apiVersion)
                  << " software=" << (choice.software ? "true" : "false") << "\n"
                  << "queueFamily=" << result.queueFamily
                  << " memoryType=" << result.memoryType
                  << " spvWords=" << result.spvWords << "\n"
                  << "elements=" << result.elementCount
                  << " iterations=" << result.iterations
                  << " stages=" << result.stages
                  << " factor=" << kFactor
                  << " mismatches=" << result.mismatches
                  << " maxAbsError=" << result.maxAbsoluteError << "\n"
                  << "submitWaitMs=" << result.submitMilliseconds << "\n"
                  << "cpuP50Ms=" << result.cpuP50Milliseconds
                  << " cpuP95Ms=" << result.cpuP95Milliseconds
                  << " gpuP50Ms=" << result.gpuP50Milliseconds
                  << " gpuP95Ms=" << result.gpuP95Milliseconds << "\n"
                  << "speedupP50=" << result.speedupP50
                  << " speedupP95=" << result.speedupP95
                  << " requiredSpeedup=" << kRequiredSpeedup
                  << " thresholdRequired="
                  << (result.thresholdRequired ? "true" : "false")
                  << " thresholdPassed="
                  << (result.thresholdPassed ? "true" : "false") << "\n"
                  << "result=" << (result.ok ? "PASS" : "FAIL");
        if (!result.ok) std::cout << " error=" << result.error;
        std::cout << "\n";
    }
    destroyInstance(instance, nullptr);
    closeLoader(loader);
    if (!result.ok) return 7;
    if (result.thresholdRequired && !result.thresholdPassed) return 8;
    return 0;
}
