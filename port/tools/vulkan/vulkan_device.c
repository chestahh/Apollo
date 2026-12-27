/*
VULKAN_DEVICE.C

The offscreen fixture requires Vulkan 1.3, dynamic rendering and
synchronization2. Report the other limits before choosing a device.
*/

/* ---------- headers */

#include "vulkan_target.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

/* ---------- private variables */

static PFN_vkGetInstanceProcAddr get_proc;
static PFN_vkDestroyInstance destroy_instance;
static PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger;
static PFN_vkDestroyDevice destroy_device;
static PFN_vkGetPhysicalDeviceProperties2 get_properties;
static PFN_vkGetPhysicalDeviceFeatures2 get_features;
static PFN_vkGetPhysicalDeviceQueueFamilyProperties get_families;
static PFN_vkGetPhysicalDeviceFormatProperties get_format;
static PFN_vkGetPhysicalDeviceImageFormatProperties get_image_format;
static PFN_vkGetPhysicalDeviceMemoryProperties get_memory;

/* ---------- private code */

#define LOAD(destination, name) \
	do { \
		(destination) = (PFN_##name)get_proc(probe->instance, #name); \
		if (!(destination)) \
		{ \
			fprintf(stderr, "Vulkan loader did not supply %s\n", #name); \
			return 0; \
		} \
	} while (0)

static VKAPI_ATTR VkBool32 VKAPI_CALL validation_message(
	VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT type,
	const VkDebugUtilsMessengerCallbackDataEXT *data,
	void *context)
{
	struct vulkan_probe *probe = context;

	(void)type;
	if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
		__atomic_fetch_add(&probe->errors, 1, __ATOMIC_RELAXED);
	fprintf(stderr, "%s\n", data->pMessage);
	return VK_FALSE;
}

static int open_instance(
	struct vulkan_probe *probe,
	int validate)
{
	PFN_vkEnumerateInstanceVersion instance_version;
	PFN_vkCreateInstance create_instance;
	PFN_vkCreateDebugUtilsMessengerEXT create_messenger;
	VkInstance instance;
	VkDebugUtilsMessengerEXT messenger;
	VkApplicationInfo application = {0};
	VkInstanceCreateInfo info = {0};
	VkDebugUtilsMessengerCreateInfoEXT debug = {0};
	const char *layer = "VK_LAYER_KHRONOS_validation";
	const char *extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	uint32_t version;
	VkResult result;

#ifdef _WIN32
	probe->loader = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (probe->loader)
		get_proc = (PFN_vkGetInstanceProcAddr)GetProcAddress(probe->loader, "vkGetInstanceProcAddr");
#else
	probe->loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
	if (probe->loader)
		get_proc = (PFN_vkGetInstanceProcAddr)dlsym(probe->loader, "vkGetInstanceProcAddr");
#endif
	if (!probe->loader || !get_proc)
	{
		fprintf(stderr, "Cannot load the 32-bit Vulkan loader or vkGetInstanceProcAddr\n");
		return 0;
	}
	LOAD(instance_version, vkEnumerateInstanceVersion);
	if (!vulkan_success("vkEnumerateInstanceVersion", instance_version(&version)))
		return 0;
	printf("32-bit Vulkan loader %u.%u.%u\n", VK_API_VERSION_MAJOR(version),
		VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));
	if (version < VK_API_VERSION_1_3)
	{
		fprintf(stderr, "The probe needs a Vulkan 1.3 loader\n");
		return 0;
	}
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "OpenCE Vulkan probe";
	application.apiVersion = VK_API_VERSION_1_3;
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	if (validate)
	{
		debug.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		debug.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		debug.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
			VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		debug.pfnUserCallback = validation_message;
		debug.pUserData = probe;
		info.pNext = &debug;
		info.enabledLayerCount = 1;
		info.ppEnabledLayerNames = &layer;
		info.enabledExtensionCount = 1;
		info.ppEnabledExtensionNames = &extension;
	}
	LOAD(create_instance, vkCreateInstance);
	result = create_instance(&info, NULL, &instance);
	if (result == VK_ERROR_INCOMPATIBLE_DRIVER)
		fprintf(stderr, "No compatible 32-bit Vulkan driver\n");
	if (result == VK_ERROR_LAYER_NOT_PRESENT && validate)
		fprintf(stderr, "Missing 32-bit %s\n", layer);
	if (result == VK_ERROR_EXTENSION_NOT_PRESENT && validate)
		fprintf(stderr, "Missing %s\n", extension);
	if (!vulkan_success("vkCreateInstance", result))
		return 0;
	probe->instance = instance;
	LOAD(destroy_instance, vkDestroyInstance);
	if (validate)
	{
		LOAD(create_messenger, vkCreateDebugUtilsMessengerEXT);
		LOAD(destroy_messenger, vkDestroyDebugUtilsMessengerEXT);
		if (!vulkan_success("vkCreateDebugUtilsMessengerEXT",
			create_messenger(probe->instance, &debug, NULL, &messenger)))
			return 0;
		probe->messenger = messenger;
		printf("validation: %s\n", layer);
	}
	return 1;
}

static void print_uuid(
	const char *name,
	const uint8_t *bytes)
{
	unsigned i;

	printf("  %s: ", name);
	for (i = 0; i < VK_UUID_SIZE; i++)
		printf("%02x", bytes[i]);
	printf("\n");
}

static int report_format(
	VkPhysicalDevice device,
	const char *name,
	VkFormat format,
	VkImageUsageFlags usage)
{
	VkFormatProperties properties;
	VkImageFormatProperties image;
	VkResult result;

	get_format(device, format, &properties);
	printf("  %s optimal features=%#x usage=%#x", name, properties.optimalTilingFeatures, usage);
	result = get_image_format(device, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
		usage, 0, &image);
	if (result == VK_ERROR_FORMAT_NOT_SUPPORTED)
		printf(" unsupported\n");
	else if (result == VK_SUCCESS)
		printf(" max=%ux%u samples=%#x\n", image.maxExtent.width, image.maxExtent.height,
			image.sampleCounts);
	else
		return vulkan_success("vkGetPhysicalDeviceImageFormatProperties", result);
	return 1;
}

static int report_limits(
	VkPhysicalDevice device,
	const VkPhysicalDeviceLimits *limits)
{
	VkPhysicalDeviceMemoryProperties memory;
	VkImageUsageFlags depth = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	uint32_t i;

	printf("  timestampPeriod=%g ns graphicsAndCompute=%u\n",
		limits->timestampPeriod, limits->timestampComputeAndGraphics);
	printf("  samplers per stage=%u per set=%u maxAnisotropy=%g sampler allocations=%u\n",
		limits->maxPerStageDescriptorSamplers, limits->maxDescriptorSetSamplers,
		limits->maxSamplerAnisotropy, limits->maxSamplerAllocationCount);
	printf("  allocations=%u uniform alignment=%" PRIu64 " storage alignment=%" PRIu64
		" nonCoherentAtomSize=%" PRIu64 " bufferImageGranularity=%" PRIu64 "\n",
		limits->maxMemoryAllocationCount, limits->minUniformBufferOffsetAlignment,
		limits->minStorageBufferOffsetAlignment, limits->nonCoherentAtomSize,
		limits->bufferImageGranularity);
	get_memory(device, &memory);
	for (i = 0; i < memory.memoryHeapCount; i++)
		printf("  heap %u bytes=%" PRIu64 " flags=%#x\n",
			i, memory.memoryHeaps[i].size, memory.memoryHeaps[i].flags);
	for (i = 0; i < memory.memoryTypeCount; i++)
		printf("  memory %u heap=%u flags=%#x\n",
			i, memory.memoryTypes[i].heapIndex, memory.memoryTypes[i].propertyFlags);
	return report_format(device, "R8G8B8A8_UNORM", VK_FORMAT_R8G8B8A8_UNORM,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
		report_format(device, "D32_SFLOAT", VK_FORMAT_D32_SFLOAT, depth) &&
		report_format(device, "D24_UNORM_S8_UINT", VK_FORMAT_D24_UNORM_S8_UINT, depth) &&
		report_format(device, "D32_SFLOAT_S8_UINT", VK_FORMAT_D32_SFLOAT_S8_UINT, depth);
}

static int graphics_family(
	VkPhysicalDevice device,
	uint32_t *family)
{
	VkQueueFamilyProperties *families;
	uint32_t count, i;

	*family = VK_QUEUE_FAMILY_IGNORED;
	get_families(device, &count, NULL);
	if (!count)
		return 1;
	families = calloc(count, sizeof(*families));
	if (!families)
	{
		fprintf(stderr, "Cannot allocate the queue family list\n");
		return 0;
	}
	get_families(device, &count, families);
	for (i = 0; i < count; i++)
	{
		printf("  queue family %u count=%u flags=%#x timestamp bits=%u\n", i,
			families[i].queueCount, families[i].queueFlags, families[i].timestampValidBits);
		if (*family == VK_QUEUE_FAMILY_IGNORED && families[i].queueCount &&
			(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
			*family = i;
	}
	free(families);
	return 1;
}

static int preference(
	VkPhysicalDeviceType type)
{
	switch (type)
	{
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
		return 4;
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
		return 3;
	case VK_PHYSICAL_DEVICE_TYPE_CPU:
		return 1;
	default:
		return 2;
	}
}

static VkSampleCountFlags image_samples(
	VkPhysicalDevice device,
	VkFormat format,
	VkImageUsageFlags usage,
	VkExtent2D extent)
{
	VkImageFormatProperties image;

	if (get_image_format(device, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
		usage, 0, &image) != VK_SUCCESS || image.maxExtent.width < extent.width ||
		image.maxExtent.height < extent.height)
		return 0;
	return image.sampleCounts;
}

static VkFormat target_depth_format(
	VkPhysicalDevice device,
	const VkPhysicalDeviceLimits *limits,
	VkSampleCountFlagBits samples)
{
	VkSampleCountFlags common, d24, d32;
	VkExtent2D extent = {MAX_TARGET_WIDTH, MAX_TARGET_HEIGHT};

	common = limits->framebufferColorSampleCounts & limits->framebufferDepthSampleCounts &
		limits->framebufferStencilSampleCounts &
		image_samples(device, COLOUR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, extent);
	if (!(image_samples(device, COLOUR_FORMAT, COLOUR_USAGE, extent) & VK_SAMPLE_COUNT_1_BIT))
		common = 0;
	/* (the coverage check assumes the standard sample locations) */
	if (!limits->standardSampleLocations)
		common &= VK_SAMPLE_COUNT_1_BIT;
	d24 = common & image_samples(device, VK_FORMAT_D24_UNORM_S8_UINT, DEPTH_USAGE, extent);
	d32 = common & image_samples(device, VK_FORMAT_D32_SFLOAT_S8_UINT, DEPTH_USAGE, extent);
	printf("  depth fixture sample mask=%#x\n", d24 | d32);
	if (d24 & samples)
		return VK_FORMAT_D24_UNORM_S8_UINT;
	if (d32 & samples)
		return VK_FORMAT_D32_SFLOAT_S8_UINT;
	return VK_FORMAT_UNDEFINED;
}

static int inspect_device(
	VkPhysicalDevice device,
	uint32_t index,
	uint32_t *family,
	int *rank,
	VkSampleCountFlagBits samples,
	VkFormat *depth,
	VkDriverId *driver_id,
	int need_lines)
{
	VkPhysicalDeviceProperties2 properties = {0};
	VkPhysicalDeviceProperties *p = &properties.properties;
	VkPhysicalDeviceVulkan11Properties identity = {0};
	VkPhysicalDeviceDriverProperties driver = {0};
	VkPhysicalDeviceFeatures2 features = {0};
	VkPhysicalDeviceVulkan13Features supported = {0};
	VkPhysicalDeviceLineRasterizationFeaturesEXT lines = {0};

	*rank = 0;
	*depth = VK_FORMAT_UNDEFINED;
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	get_properties(device, &properties);
	printf("device %u: %s vendor=%04x device=%04x API=%u.%u.%u driver=%#x\n",
		index, p->deviceName, p->vendorID, p->deviceID, VK_API_VERSION_MAJOR(p->apiVersion),
		VK_API_VERSION_MINOR(p->apiVersion), VK_API_VERSION_PATCH(p->apiVersion), p->driverVersion);
	if (p->apiVersion < VK_API_VERSION_1_3)
	{
		printf("  rejected: needs Vulkan 1.3\n");
		return 1;
	}

	driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
	identity.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
	identity.pNext = &driver;
	properties.pNext = &identity;
	get_properties(device, &properties);
	*driver_id = driver.driverID;
	printf("  driver %u: %s %s\n", driver.driverID, driver.driverName, driver.driverInfo);
	print_uuid("device UUID", identity.deviceUUID);
	print_uuid("pipeline cache UUID", p->pipelineCacheUUID);
	printf("  maxMemoryAllocationSize=%" PRIu64 "\n", identity.maxMemoryAllocationSize);

	supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	features.pNext = &supported;
	if (need_lines)
	{
		lines.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT;
		supported.pNext = &lines;
	}
	get_features(device, &features);
	printf("  dynamicRendering=%u synchronization2=%u independentBlend=%u samplerAnisotropy=%u\n",
		supported.dynamicRendering, supported.synchronization2,
		features.features.independentBlend, features.features.samplerAnisotropy);
	if (!graphics_family(device, family) || !report_limits(device, &p->limits))
		return 0;
	if (!supported.dynamicRendering)
		printf("  rejected: missing dynamicRendering\n");
	else if (!supported.synchronization2)
		printf("  rejected: missing synchronization2\n");
	else if (need_lines && !lines.bresenhamLines)
		printf("  rejected: the GL line coverage check requires Bresenham lines\n");
	else if (*family == VK_QUEUE_FAMILY_IGNORED)
		printf("  rejected: no graphics queue\n");
	else
	{
		if (samples)
		{
			*depth = target_depth_format(device, &p->limits, samples);
			if (*depth == VK_FORMAT_UNDEFINED)
			{
				printf("  rejected: unsupported %ux colour or depth/stencil target\n", samples);
				return 1;
			}
		}
		*rank = preference(p->deviceType);
	}
	return 1;
}

static int select_device(
	struct vulkan_probe *probe,
	uint32_t requested,
	int list)
{
	PFN_vkEnumeratePhysicalDevices enumerate;
	VkPhysicalDevice *devices;
	uint32_t count, i, family, selected = AUTOMATIC_DEVICE;
	int rank, best = 0, success;
	VkFormat depth;
	VkDriverId driver;
	VkSampleCountFlagBits samples = list || probe->mode != probe_queue ? probe->samples : 0;
	unsigned size = vulkan_texture_size(probe);
	VkExtent2D texture = {size, size};

	LOAD(enumerate, vkEnumeratePhysicalDevices);
	LOAD(get_properties, vkGetPhysicalDeviceProperties2);
	LOAD(get_features, vkGetPhysicalDeviceFeatures2);
	LOAD(get_families, vkGetPhysicalDeviceQueueFamilyProperties);
	LOAD(get_format, vkGetPhysicalDeviceFormatProperties);
	LOAD(get_image_format, vkGetPhysicalDeviceImageFormatProperties);
	LOAD(get_memory, vkGetPhysicalDeviceMemoryProperties);
	if (!vulkan_success("vkEnumeratePhysicalDevices", enumerate(probe->instance, &count, NULL)))
		return 0;
	if (!count)
	{
		fprintf(stderr, "No Vulkan physical devices\n");
		return 0;
	}
	devices = calloc(count, sizeof(*devices));
	if (!devices)
	{
		fprintf(stderr, "Cannot allocate the physical device list\n");
		return 0;
	}
	success = vulkan_success("vkEnumeratePhysicalDevices", enumerate(probe->instance, &count, devices));
	for (i = 0; success && i < count; i++)
	{
		success = inspect_device(devices[i], i, &family, &rank, samples, &depth, &driver,
			probe->draws && (probe->draws->topologies & (1u << draw_lines)));
		if (success && rank && size &&
			!(image_samples(devices[i], TEXTURE_FORMAT(probe->mode), TEXTURE_USAGE, texture) & VK_SAMPLE_COUNT_1_BIT))
		{
			printf("  rejected: missing sampled texture or transfer support\n");
			continue;
		}
		if (success && rank > best && (requested == AUTOMATIC_DEVICE || requested == i))
		{
			selected = i;
			best = rank;
			probe->physical = devices[i];
			probe->driver = driver;
			probe->family = family;
			probe->depth_format = depth;
		}
	}
	free(devices);
	if (!success || list)
		return success;
	if (requested != AUTOMATIC_DEVICE && requested >= count)
	{
		fprintf(stderr, "No Vulkan device at index %u\n", requested);
		return 0;
	}
	if (!best)
	{
		fprintf(stderr, "No compatible Vulkan device for this selection\n");
		return 0;
	}
	get_memory(probe->physical, &probe->memory);
	printf("selected device %u, graphics family %u, queue 0\n", selected, probe->family);
	return 1;
}

/* ---------- public code */

int vulkan_success(
	const char *operation,
	VkResult result)
{
	if (result == VK_SUCCESS)
		return 1;
	fprintf(stderr, "%s failed (VkResult %d)%s\n", operation, result,
		result == VK_ERROR_DEVICE_LOST ? " device lost" : "");
	return 0;
}

int vulkan_open(
	struct vulkan_probe *probe,
	int validate,
	uint32_t requested,
	int list)
{
	PFN_vkCreateDevice create_device;
	PFN_vkGetDeviceQueue get_queue;
	VkDevice device;
	VkDeviceQueueCreateInfo queue = {0};
	VkDeviceCreateInfo info = {0};
	VkPhysicalDeviceVulkan13Features enabled = {0};
	VkPhysicalDeviceLineRasterizationFeaturesEXT lines = {0};
	const char *extension = VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME;
	float priority = 1.0f;

	if (!open_instance(probe, validate) || !select_device(probe, requested, list))
		return 0;
	if (list)
		return 1;

	LOAD(create_device, vkCreateDevice);
	LOAD(destroy_device, vkDestroyDevice);
	LOAD(get_queue, vkGetDeviceQueue);
	LOAD(probe->get_device_proc, vkGetDeviceProcAddr);
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = probe->family;
	queue.queueCount = 1;
	queue.pQueuePriorities = &priority;
	enabled.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	enabled.dynamicRendering = VK_TRUE;
	enabled.synchronization2 = VK_TRUE;
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	if (probe->draws && (probe->draws->topologies & (1u << draw_lines)))
	{
		lines.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT;
		lines.bresenhamLines = VK_TRUE;
		enabled.pNext = &lines;
		info.enabledExtensionCount = 1;
		info.ppEnabledExtensionNames = &extension;
	}
	info.pNext = &enabled;
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &queue;
	if (!vulkan_success("vkCreateDevice", create_device(probe->physical, &info, NULL, &device)))
		return 0;
	probe->device = device;
	get_queue(probe->device, probe->family, 0, &probe->queue);
	return 1;
}

void vulkan_close(
	struct vulkan_probe *probe)
{
	if (probe->device)
		destroy_device(probe->device, NULL);
	if (probe->messenger)
		destroy_messenger(probe->instance, probe->messenger, NULL);
	if (probe->instance && destroy_instance)
		destroy_instance(probe->instance, NULL);
	if (probe->loader)
	{
#ifdef _WIN32
		FreeLibrary(probe->loader);
#else
		dlclose(probe->loader);
#endif
	}
}
