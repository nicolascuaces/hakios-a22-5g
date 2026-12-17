/*
 * vk_test: does Vulkan work on the Mali? PanVK (tools/mk-panvk.sh: Mesa's Vulkan driver for Valhall v9, through
 * RedwoodMali) is loaded straight from /redwood/lib -- iOS has no Vulkan loader -- and asked, step by step:
 *
 *   1. an instance, and the GPU it finds: its name, its Vulkan version, the driver's
 *   2. a device with a queue that computes and draws
 *   3. a compute shader (vk_test_fill.h, from GLSL: v[i] = i * 3 + 1) over 4096 numbers, and the numbers read back
 *   4. a triangle (vk_test_tri.vert/.frag): a render pass that clears a 256 x 256 picture and draws three vertices
 *      from a vertex buffer, red, green and blue, interpolated; the picture copied to memory the processor sees and
 *      checked -- the background, each corner's colour, the middle's mix, how many pixels it covers -- and drawn
 *      into the log as 32 x 16 characters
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
#include <time.h>
#include <unistd.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "vk_test_fill.h"
#include "vk_test_tri_frag.h"
#include "vk_test_tri_vert.h"

#define COUNT 4096
#define SIDE 256 /* the triangle's picture: SIDE x SIDE, RGBA8 */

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

static PFN_vkGetDeviceProcAddr gdpa;
#define DEV_FN(name) PFN_##name name = (PFN_##name)gdpa(device, #name)

/* a memory type among those allowed with every property wanted, or UINT32_MAX */
static uint32_t
memory_type(const VkPhysicalDeviceMemoryProperties *mem, uint32_t allowed, VkMemoryPropertyFlags want)
{
	for (uint32_t i = 0; i < mem->memoryTypeCount; i++) {
		if ((allowed & (1u << i)) && (mem->memoryTypes[i].propertyFlags & want) == want) {
			return i;
		}
	}
	return UINT32_MAX;
}

static double
now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* a pixel's colour, near what is wanted (each channel within slack) */
static int
near(const uint8_t *p, int r, int g, int b, int slack)
{
	return abs(p[0] - r) <= slack && abs(p[1] - g) <= slack && abs(p[2] - b) <= slack && p[3] == 255;
}

/* 4. a triangle, drawn and read back */
static int
triangle(const VkPhysicalDeviceMemoryProperties *mem, VkQueue queue, uint32_t family)
{
	DEV_FN(vkCreateImage);
	DEV_FN(vkGetImageMemoryRequirements);
	DEV_FN(vkBindImageMemory);
	DEV_FN(vkCreateImageView);
	DEV_FN(vkCreateBuffer);
	DEV_FN(vkGetBufferMemoryRequirements);
	DEV_FN(vkAllocateMemory);
	DEV_FN(vkBindBufferMemory);
	DEV_FN(vkMapMemory);
	DEV_FN(vkCreateRenderPass);
	DEV_FN(vkCreateFramebuffer);
	DEV_FN(vkCreateShaderModule);
	DEV_FN(vkCreatePipelineLayout);
	DEV_FN(vkCreateGraphicsPipelines);
	DEV_FN(vkCreateCommandPool);
	DEV_FN(vkAllocateCommandBuffers);
	DEV_FN(vkBeginCommandBuffer);
	DEV_FN(vkCmdBeginRenderPass);
	DEV_FN(vkCmdBindPipeline);
	DEV_FN(vkCmdBindVertexBuffers);
	DEV_FN(vkCmdDraw);
	DEV_FN(vkCmdEndRenderPass);
	DEV_FN(vkCmdCopyImageToBuffer);
	DEV_FN(vkCmdPipelineBarrier);
	DEV_FN(vkEndCommandBuffer);
	DEV_FN(vkCreateFence);
	DEV_FN(vkQueueSubmit);
	DEV_FN(vkWaitForFences);

	/* the picture: device memory, drawn into and copied from */
	VkImageCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
		.format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { SIDE, SIDE, 1 }, .mipLevels = 1, .arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	VkImage image;
	VkMemoryRequirements req;
	VkDeviceMemory image_mem;
	uint32_t type;

	CHECK("vkCreateImage", vkCreateImage(device, &ici, NULL, &image));
	vkGetImageMemoryRequirements(device, image, &req);
	type = memory_type(mem, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	type = type != UINT32_MAX ? type : memory_type(mem, req.memoryTypeBits, 0);
	VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
		                     .memoryTypeIndex = type };
	CHECK("vkAllocateMemory (picture)", vkAllocateMemory(device, &mai, NULL, &image_mem));
	CHECK("vkBindImageMemory", vkBindImageMemory(device, image, image_mem, 0));
	VkImageViewCreateInfo ivci = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = VK_FORMAT_R8G8B8A8_UNORM,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	VkImageView view;
	CHECK("vkCreateImageView", vkCreateImageView(device, &ivci, NULL, &view));

	/* two buffers the processor sees: the vertices, and the picture read back */
	const float vertices[] = {
		0.0f, -0.8f, 1.0f, 0.0f, 0.0f,  /* top, red */
		-0.8f, 0.8f, 0.0f, 1.0f, 0.0f,  /* bottom left, green */
		0.8f, 0.8f, 0.0f, 0.0f, 1.0f,   /* bottom right, blue */
	};
	VkBuffer buffers[2];
	VkDeviceMemory buffer_mem[2];
	void *mapped[2];
	VkDeviceSize sizes[2] = { sizeof(vertices), SIDE * SIDE * 4 };
	VkBufferUsageFlags usages[2] = { VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_BUFFER_USAGE_TRANSFER_DST_BIT };

	for (int i = 0; i < 2; i++) {
		VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sizes[i],
			                   .usage = usages[i] };

		CHECK("vkCreateBuffer", vkCreateBuffer(device, &bci, NULL, &buffers[i]));
		vkGetBufferMemoryRequirements(device, buffers[i], &req);
		mai.allocationSize = req.size;
		mai.memoryTypeIndex = memory_type(mem, req.memoryTypeBits,
		    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		CHECK("vkAllocateMemory (buffer)", vkAllocateMemory(device, &mai, NULL, &buffer_mem[i]));
		CHECK("vkBindBufferMemory", vkBindBufferMemory(device, buffers[i], buffer_mem[i], 0));
		CHECK("vkMapMemory", vkMapMemory(device, buffer_mem[i], 0, VK_WHOLE_SIZE, 0, &mapped[i]));
	}
	memcpy(mapped[0], vertices, sizeof(vertices));
	memset(mapped[1], 0xee, SIDE * SIDE * 4);

	/* a render pass: cleared, drawn, kept, and left ready to be copied */
	VkAttachmentDescription color = {
		.format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
		.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	};
	VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription subpass = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
		                         .colorAttachmentCount = 1, .pColorAttachments = &color_ref };
	VkSubpassDependency after = {
		.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
		.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
		.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
	};
	VkRenderPassCreateInfo rpci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
		                        .pAttachments = &color, .subpassCount = 1, .pSubpasses = &subpass,
		                        .dependencyCount = 1, .pDependencies = &after };
	VkRenderPass pass;
	CHECK("vkCreateRenderPass", vkCreateRenderPass(device, &rpci, NULL, &pass));
	VkFramebufferCreateInfo fbci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass,
		                         .attachmentCount = 1, .pAttachments = &view, .width = SIDE, .height = SIDE,
		                         .layers = 1 };
	VkFramebuffer framebuffer;
	CHECK("vkCreateFramebuffer", vkCreateFramebuffer(device, &fbci, NULL, &framebuffer));

	/* the pipeline: two shaders, vec2 position + vec3 colour a vertex, a fixed viewport */
	VkShaderModuleCreateInfo vsci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		                          .codeSize = sizeof(vk_test_tri_vert_spv), .pCode = vk_test_tri_vert_spv };
	VkShaderModuleCreateInfo fsci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		                          .codeSize = sizeof(vk_test_tri_frag_spv), .pCode = vk_test_tri_frag_spv };
	VkShaderModule vs, fs;
	CHECK("vkCreateShaderModule (vertex)", vkCreateShaderModule(device, &vsci, NULL, &vs));
	CHECK("vkCreateShaderModule (fragment)", vkCreateShaderModule(device, &fsci, NULL, &fs));
	VkPipelineShaderStageCreateInfo stages[2] = {
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
		  .module = vs, .pName = "main" },
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
		  .module = fs, .pName = "main" },
	};
	VkVertexInputBindingDescription vbind = { 0, 5 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX };
	VkVertexInputAttributeDescription vattr[2] = {
		{ 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 },
		{ 1, 0, VK_FORMAT_R32G32B32_SFLOAT, 2 * sizeof(float) },
	};
	VkPipelineVertexInputStateCreateInfo vin = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 1,
		.pVertexBindingDescriptions = &vbind, .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = vattr,
	};
	VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		                                      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
	VkViewport viewport = { 0, 0, SIDE, SIDE, 0, 1 };
	VkRect2D scissor = { { 0, 0 }, { SIDE, SIDE } };
	VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		                                 .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1,
		                                 .pScissors = &scissor };
	VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		                                      .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
		                                      .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1.0f };
	VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		                                    .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
	VkPipelineColorBlendAttachmentState blend = { .colorWriteMask = 0xf };
	VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		                                   .attachmentCount = 1, .pAttachments = &blend };
	VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	VkPipelineLayout layout;
	CHECK("vkCreatePipelineLayout (graphics)", vkCreatePipelineLayout(device, &plci, NULL, &layout));
	VkGraphicsPipelineCreateInfo gpci = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages,
		.pVertexInputState = &vin, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
		.pMultisampleState = &ms, .pColorBlendState = &cb, .layout = layout, .renderPass = pass, .subpass = 0,
	};
	VkPipeline pipeline;
	double t0 = now_ms();
	CHECK("vkCreateGraphicsPipelines", vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gpci, NULL, &pipeline));
	say("graphics pipeline made in %.1f ms (vertex and fragment shaders compiled for the Mali)", now_ms() - t0);

	/* the commands: clear, draw 3 vertices, copy the picture out, make it visible to the processor */
	VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
	VkCommandPool cmdpool;
	CHECK("vkCreateCommandPool (graphics)", vkCreateCommandPool(device, &cpi, NULL, &cmdpool));
	VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cmdpool,
		                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
	VkCommandBuffer cmd;
	CHECK("vkAllocateCommandBuffers (graphics)", vkAllocateCommandBuffers(device, &cbai, &cmd));
	VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
	CHECK("vkBeginCommandBuffer (graphics)", vkBeginCommandBuffer(cmd, &cbbi));
	VkClearValue clear = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } };
	VkRenderPassBeginInfo rpbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass,
		                       .framebuffer = framebuffer, .renderArea = scissor, .clearValueCount = 1,
		                       .pClearValues = &clear };
	VkDeviceSize zero = 0;
	vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	vkCmdBindVertexBuffers(cmd, 0, 1, &buffers[0], &zero);
	vkCmdDraw(cmd, 3, 1, 0, 0);
	vkCmdEndRenderPass(cmd);
	VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		                     .imageExtent = { SIDE, SIDE, 1 } };
	vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffers[1], 1, &region);
	VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		                    .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, NULL, 0,
	    NULL);
	CHECK("vkEndCommandBuffer (graphics)", vkEndCommandBuffer(cmd));

	VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence fence;
	CHECK("vkCreateFence (graphics)", vkCreateFence(device, &fci, NULL, &fence));
	VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
	t0 = now_ms();
	CHECK("vkQueueSubmit (graphics)", vkQueueSubmit(queue, 1, &si, fence));
	CHECK("vkWaitForFences (graphics)", vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
	say("triangle drawn and copied out in %.1f ms", now_ms() - t0);

	/* the picture, checked */
	const uint8_t *px = mapped[1];
#define AT(x, y) (px + ((y) * SIDE + (x)) * 4)
	unsigned covered = 0, untouched = 0;

	for (unsigned i = 0; i < SIDE * SIDE; i++) {
		const uint8_t *p = px + i * 4;

		untouched += p[0] == 0xee && p[1] == 0xee && p[2] == 0xee && p[3] == 0xee;
		covered += !(p[0] == 0 && p[1] == 0 && p[2] == 0);
	}
	/* the vertices in pixels: (128, 25.6), (25.6, 230.4), (230.4, 230.4); its area 0.5 * 204.8 * 204.8 = 20972 */
	struct {
		const char *what;
		int x, y, r, g, b, slack;
	} probes[] = {
		{ "background (2,2)", 2, 2, 0, 0, 0, 0 },
		{ "background (253,253)", 253, 253, 0, 0, 0, 0 },
		{ "near the top, red", 128, 32, 255, 0, 0, 50 },
		{ "near bottom left, green", 34, 226, 0, 255, 0, 50 },
		{ "near bottom right, blue", 222, 226, 0, 0, 255, 50 },
		{ "the middle, a third each", 128, 162, 85, 85, 85, 25 },
	};
	unsigned bad = 0;

	for (unsigned i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
		const uint8_t *p = AT(probes[i].x, probes[i].y);
		int ok = near(p, probes[i].r, probes[i].g, probes[i].b, probes[i].slack);

		bad += !ok;
		say("pixel %s: %u %u %u %u %s", probes[i].what, p[0], p[1], p[2], p[3], ok ? "ok" : "WRONG");
	}
	say("%u pixels covered (about 20972 wanted), %u never written", covered, untouched);
	/* the picture in characters: R G B for a colour that leads, # for a mix, . for the background */
	for (int row = 0; row < 16; row++) {
		char line[33];

		for (int col = 0; col < 32; col++) {
			const uint8_t *p = AT(col * 8 + 4, row * 16 + 8);
			int top = p[0] > p[1] ? (p[0] > p[2] ? 0 : 2) : (p[1] > p[2] ? 1 : 2);

			line[col] = p[0] + p[1] + p[2] == 0 ? '.' : p[top] > 160 ? "RGB"[top] : '#';
		}
		line[32] = 0;
		say("| %s |", line);
	}
	if (bad != 0 || untouched != 0 || covered < 20972 * 97 / 100 || covered > 20972 * 103 / 100) {
		say("FAILED: the triangle is not as drawn (%u pixels wrong of %zu looked at)", bad,
		    sizeof(probes) / sizeof(probes[0]));
		say_mesa_log();
		return 1;
	}
	say("PASSED: the GPU drew the triangle, every pixel looked at is right");
	return 0;
#undef AT
}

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

	/* 2. a device with a queue that computes and draws */
	VkQueueFamilyProperties families[8];
	uint32_t nf = 8, family = UINT32_MAX;

	vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nf, families);
	for (uint32_t i = 0; i < nf && family == UINT32_MAX; i++) {
		if ((families[i].queueFlags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)) ==
		    (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)) {
			family = i;
		}
	}
	if (family == UINT32_MAX) {
		say("FAILED: no queue family that computes and draws (%u families)", nf);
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

	gdpa = vkGetDeviceProcAddr;
	return triangle(&mem, queue, family);
}
