/*
 * vk_test: does Vulkan work on the Mali? PanVK (tools/mk-panvk.sh: Mesa's Vulkan driver for Valhall v9, through
 * RedwoodMali) is loaded straight from /redwood/lib -- iOS has no Vulkan loader -- and asked, step by step:
 *
 *   1. an instance, and the GPU it finds: its name, its Vulkan version, the driver's
 *   2. a device with a queue that computes
 *   3. a compute shader (vk_test_fill.h, from GLSL: v[i] = i * 3 + 1) over 4096 numbers, and the numbers read back
 *
 * Each step's outcome is one line "vk_test: ..." into the kernel's log, kept ("!", kern.redwood.say). It stops at the
 * first step that fails, saying which and with what VkResult.
 *
 *   vk_test [LIBRARY]     (default /redwood/lib/libvulkan_panfrost.dylib)
 */
#include <dlfcn.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "vk_test_fill.h"

#define COUNT 4096

static void
say(const char *format, ...)
{
	char line[300] = "!vk_test: ";
	size_t at = strlen(line);
	va_list ap;

	va_start(ap, format);
	vsnprintf(line + at, sizeof(line) - at, format, ap);
	va_end(ap);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
}

#define MESA_LOG "/private/var/tmp/vk_test.mesa.log"

/* what Mesa said (MESA_LOG_FILE), into the kernel's log as well: the first 60 lines */
static void
say_mesa_log(void)
{
	FILE *f = fopen(MESA_LOG, "r");
	char text[280];
	unsigned lines = 0;

	if (f == NULL) {
		say("(Mesa wrote nothing to %s)", MESA_LOG);
		return;
	}
	/* the first 20 lines, then those that say how a job ended (PANVK_DEBUG=trace decodes each after it ran) */
	while (lines < 90 && fgets(text, sizeof(text), f) != NULL) {
		text[strcspn(text, "\n")] = 0;
		if (lines < 20 || strcasestr(text, "status") || strcasestr(text, "exception") || strcasestr(text, "fault") ||
		    strcasestr(text, "incomplete") || strcasestr(text, "job") || strcasestr(text, "error") ||
		    strcasestr(text, "fail")) {
			say("mesa: %s", text);
			lines++;
		}
	}
	fclose(f);
}

/* a crash: where, as image+offset (the image's own addresses, for llvm-symbolizer on the host), and the frames above */
static void
say_address(const char *what, uintptr_t address)
{
	Dl_info info;

	if (address != 0 && dladdr((void *)address, &info) && info.dli_fname != NULL) {
		const char *image = strrchr(info.dli_fname, '/');

		say("crash %s %#lx = %s+%#lx (%s)", what, (unsigned long)address, image ? image + 1 : info.dli_fname,
		    (unsigned long)(address - (uintptr_t)info.dli_fbase), info.dli_sname ? info.dli_sname : "?");
	} else {
		say("crash %s %#lx", what, (unsigned long)address);
	}
}

static void
crashed(int number, siginfo_t *info, void *context)
{
	const ucontext_t *uc = context;
	uintptr_t fp = (uintptr_t)uc->uc_mcontext->__ss.__fp;

	say("crash: signal %d at address %p", number, info->si_addr);
	say_address("pc", (uintptr_t)uc->uc_mcontext->__ss.__pc);
	say_address("lr", (uintptr_t)uc->uc_mcontext->__ss.__lr);
	for (int i = 0; i < 16 && fp != 0 && (fp & 7) == 0; i++) {
		uintptr_t *frame = (uintptr_t *)fp;

		say_address("frame", frame[1]);
		if (frame[0] <= fp) {
			break;
		}
		fp = frame[0];
	}
	say_mesa_log();
	signal(number, SIG_DFL);
	raise(number);
}

static void
catch_crashes(void)
{
	static char stack[64 << 10];
	stack_t ss = { .ss_sp = stack, .ss_size = sizeof(stack) };
	struct sigaction sa = { .sa_sigaction = crashed, .sa_flags = SA_SIGINFO | SA_ONSTACK };
	int signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE, SIGTRAP };

	sigaltstack(&ss, NULL);
	for (unsigned i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
		sigaction(signals[i], &sa, NULL);
	}
}

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance instance;
static VkDevice device;

#define INSTANCE_FN(name) PFN_##name name = (PFN_##name)gipa(instance, #name)
#define DEVICE_FN(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(device, #name)

#define CHECK(what, call)                                                                 \
	do {                                                                              \
		VkResult r_ = (call);                                                     \
		if (r_ != VK_SUCCESS) {                                                   \
			say("FAILED at %s: VkResult %d", what, r_);                       \
			say_mesa_log();                                                   \
			return 1;                                                         \
		}                                                                         \
	} while (0)

int
main(int argc, char **argv)
{
	const char *library = argc > 1 ? argv[1] : "/redwood/lib/libvulkan_panfrost.dylib";
	void *driver;

	/* (PanVK says v9 is not conformant and asks to be told that it is wanted all the same) */
	setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
	catch_crashes();
	unlink(MESA_LOG);
	/* (what Mesa prints rather than logs -- a job's fault, before it aborts -- goes there as well) */
	freopen(MESA_LOG, "a", stderr);
	setvbuf(stderr, NULL, _IONBF, 0);
	setenv("MESA_LOG_FILE", MESA_LOG, 0);
	setenv("MESA_LOG_LEVEL", "debug", 0);
	setenv("PANVK_DEBUG", "startup", 0);
	setenv("MESA_DEBUG", "1", 0);

	/* 1. the driver, an instance, the GPU */
	driver = dlopen(library, RTLD_NOW | RTLD_LOCAL);
	if (driver == NULL) {
		say("FAILED to load %s: %s", library, dlerror());
		return 1;
	}
	gipa = (PFN_vkGetInstanceProcAddr)dlsym(driver, "vk_icdGetInstanceProcAddr");
	if (gipa == NULL) {
		say("FAILED: %s has no vk_icdGetInstanceProcAddr", library);
		return 1;
	}
	INSTANCE_FN(vkCreateInstance);
	VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vk_test",
		                  .apiVersion = VK_API_VERSION_1_1 };
	VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
	CHECK("vkCreateInstance", vkCreateInstance(&ici, NULL, &instance));
	say("instance made; looking for the GPU");

	INSTANCE_FN(vkEnumeratePhysicalDevices);
	INSTANCE_FN(vkGetPhysicalDeviceProperties);
	INSTANCE_FN(vkGetPhysicalDeviceQueueFamilyProperties);
	INSTANCE_FN(vkGetPhysicalDeviceMemoryProperties);
	INSTANCE_FN(vkCreateDevice);
	INSTANCE_FN(vkGetDeviceProcAddr);
	uint32_t n = 1;
	VkPhysicalDevice gpu;

	CHECK("vkEnumeratePhysicalDevices", vkEnumeratePhysicalDevices(instance, &n, &gpu));
	if (n == 0) {
		say("FAILED: no GPU found");
		return 1;
	}
	VkPhysicalDeviceProperties props;

	vkGetPhysicalDeviceProperties(gpu, &props);
	say("GPU '%s', Vulkan %u.%u.%u, driver %#x, vendor %#x device %#x", props.deviceName,
	    VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
	    VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion, props.vendorID, props.deviceID);

	/* 2. a device with a compute queue */
	VkQueueFamilyProperties families[8];
	uint32_t nf = 8, family = UINT32_MAX;

	vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nf, families);
	for (uint32_t i = 0; i < nf && family == UINT32_MAX; i++) {
		if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
			family = i;
		}
	}
	if (family == UINT32_MAX) {
		say("FAILED: no queue family that computes (%u families)", nf);
		return 1;
	}
	float priority = 1.0f;
	VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
		                        .queueCount = 1, .pQueuePriorities = &priority };
	VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
		                   .pQueueCreateInfos = &qci };
	CHECK("vkCreateDevice", vkCreateDevice(gpu, &dci, NULL, &device));
	say("device made, queue family %u of %u", family, nf);

	DEVICE_FN(vkGetDeviceQueue);
	DEVICE_FN(vkCreateBuffer);
	DEVICE_FN(vkGetBufferMemoryRequirements);
	DEVICE_FN(vkAllocateMemory);
	DEVICE_FN(vkBindBufferMemory);
	DEVICE_FN(vkMapMemory);
	DEVICE_FN(vkCreateShaderModule);
	DEVICE_FN(vkCreateDescriptorSetLayout);
	DEVICE_FN(vkCreatePipelineLayout);
	DEVICE_FN(vkCreateComputePipelines);
	DEVICE_FN(vkCreateDescriptorPool);
	DEVICE_FN(vkAllocateDescriptorSets);
	DEVICE_FN(vkUpdateDescriptorSets);
	DEVICE_FN(vkCreateCommandPool);
	DEVICE_FN(vkAllocateCommandBuffers);
	DEVICE_FN(vkBeginCommandBuffer);
	DEVICE_FN(vkCmdBindPipeline);
	DEVICE_FN(vkCmdBindDescriptorSets);
	DEVICE_FN(vkCmdDispatch);
	DEVICE_FN(vkEndCommandBuffer);
	DEVICE_FN(vkCreateFence);
	DEVICE_FN(vkQueueSubmit);
	DEVICE_FN(vkWaitForFences);
	VkQueue queue;

	vkGetDeviceQueue(device, family, 0, &queue);

	/* 3. a buffer the processor can see, a compute shader that fills it, and the numbers read back */
	VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = COUNT * 4,
		                   .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
	VkBuffer buffer;
	VkMemoryRequirements req;
	VkPhysicalDeviceMemoryProperties mem;
	uint32_t type = UINT32_MAX;

	CHECK("vkCreateBuffer", vkCreateBuffer(device, &bci, NULL, &buffer));
	vkGetBufferMemoryRequirements(device, buffer, &req);
	vkGetPhysicalDeviceMemoryProperties(gpu, &mem);
	for (uint32_t i = 0; i < mem.memoryTypeCount && type == UINT32_MAX; i++) {
		VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

		if ((req.memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want) {
			type = i;
		}
	}
	if (type == UINT32_MAX) {
		say("FAILED: no memory the processor sees coherently (%u types)", mem.memoryTypeCount);
		return 1;
	}
	VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
		                     .memoryTypeIndex = type };
	VkDeviceMemory memory;
	uint32_t *values;

	CHECK("vkAllocateMemory", vkAllocateMemory(device, &mai, NULL, &memory));
	CHECK("vkBindBufferMemory", vkBindBufferMemory(device, buffer, memory, 0));
	CHECK("vkMapMemory", vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&values));
	memset(values, 0xee, COUNT * 4);

	VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		                          .codeSize = sizeof(vk_test_fill_spv), .pCode = vk_test_fill_spv };
	VkShaderModule module;
	CHECK("vkCreateShaderModule", vkCreateShaderModule(device, &smci, NULL, &module));
	VkDescriptorSetLayoutBinding binding = { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		                                 .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
	VkDescriptorSetLayoutCreateInfo dslci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		                                  .bindingCount = 1, .pBindings = &binding };
	VkDescriptorSetLayout dsl;
	CHECK("vkCreateDescriptorSetLayout", vkCreateDescriptorSetLayout(device, &dslci, NULL, &dsl));
	VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
		                            .pSetLayouts = &dsl };
	VkPipelineLayout layout;
	CHECK("vkCreatePipelineLayout", vkCreatePipelineLayout(device, &plci, NULL, &layout));
	VkComputePipelineCreateInfo cpci = {
		.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
		.stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
		           .module = module, .pName = "main" },
		.layout = layout,
	};
	VkPipeline pipeline;
	CHECK("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, NULL, &pipeline));
	say("compute pipeline made (the shader compiled for the Mali)");

	VkDescriptorPoolSize ps = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1 };
	VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
		                            .poolSizeCount = 1, .pPoolSizes = &ps };
	VkDescriptorPool pool;
	CHECK("vkCreateDescriptorPool", vkCreateDescriptorPool(device, &dpci, NULL, &pool));
	VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool,
		                             .descriptorSetCount = 1, .pSetLayouts = &dsl };
	VkDescriptorSet set;
	CHECK("vkAllocateDescriptorSets", vkAllocateDescriptorSets(device, &dsai, &set));
	VkDescriptorBufferInfo dbi = { .buffer = buffer, .offset = 0, .range = VK_WHOLE_SIZE };
	VkWriteDescriptorSet wds = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
		                     .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		                     .pBufferInfo = &dbi };
	vkUpdateDescriptorSets(device, 1, &wds, 0, NULL);

	VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
	VkCommandPool cmdpool;
	CHECK("vkCreateCommandPool", vkCreateCommandPool(device, &cpi, NULL, &cmdpool));
	VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cmdpool,
		                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
	VkCommandBuffer cmd;
	CHECK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(device, &cbai, &cmd));
	VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
	CHECK("vkBeginCommandBuffer", vkBeginCommandBuffer(cmd, &cbbi));
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
	vkCmdDispatch(cmd, COUNT / 64, 1, 1);
	CHECK("vkEndCommandBuffer", vkEndCommandBuffer(cmd));

	VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence fence;
	CHECK("vkCreateFence", vkCreateFence(device, &fci, NULL, &fence));
	VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
	CHECK("vkQueueSubmit", vkQueueSubmit(queue, 1, &si, fence));
	CHECK("vkWaitForFences", vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));

	unsigned wrong = 0, first_wrong = COUNT, wrong_early = 0;

	/* right after the fence, and again once the device is idle and a while has gone: a fence that says done too
	 * early shows as numbers that come right only the second time */
	for (unsigned i = 0; i < COUNT; i++) {
		wrong_early += values[i] != i * 3u + 1u;
	}
	DEVICE_FN(vkDeviceWaitIdle);
	vkDeviceWaitIdle(device);
	usleep(300000);
	say("after the fence %u of %u wrong; after the device was idle and 300 ms:", wrong_early, COUNT);
	for (unsigned i = 0; i < COUNT; i++) {
		if (values[i] != i * 3u + 1u) {
			wrong++;
			first_wrong = first_wrong < i ? first_wrong : i;
		}
	}
	say_mesa_log();
	if (wrong != 0) {
		say("FAILED: %u of %u numbers wrong, the first at %u: %#x (v[0..3] %#x %#x %#x %#x)", wrong, COUNT, first_wrong,
		    values[first_wrong], values[0], values[1], values[2], values[3]);
		return 1;
	}
	say("PASSED: the GPU computed %u numbers, all of them right (v[4095] = %u)", COUNT, values[COUNT - 1]);
	return 0;
}
