/*
 * vkmetal_test: does Metal over Vulkan work on the Mali (RedwoodVkMetal.bundle, tools/mk-metal2vk.sh)? Three steps, each
 * one line or more "vkmetal_test: ..." into the kernel's log, kept:
 *
 *   1. the runtime alone, no Metal.framework: the bridge's own self-test (nmb_selftest, out of the bundle): a device on
 *      PanVK, its example library, a compute, a draw, a texture over imported pages -- and, given QuartzCore's
 *      metallib, every function in it compiled for the Mali
 *   2. Metal itself: MTLCreateSystemDefaultDevice() (metal_props must have named the bundle on IOAcceleratorES first,
 *      boot-arg metal=1), and a compute pipeline from the example library (bare AIR, through the frontend:
 *      scale_and_offset, out[i] = in[i] * 2 + i over 1000 floats), the numbers checked
 *   3. a draw through Metal: a 64 x 64 RGBA8 texture cleared blue, the example's colored quad over its top-left
 *      quarter, the pixels read back and checked
 *
 *   vkmetal_test selftest [QUARTZCORE_METALLIB]   step 1 alone
 *   vkmetal_test metal [AIR]                     steps 2 and 3 (default /redwood/share/vkmetal_examples.air)
 * (two processes: a crash in one step leaves the other to run)
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>

static const char kBundle[] = "/redwood/lib/RedwoodVkMetal.bundle/RedwoodVkMetal";

static void
say(const char *format, ...)
{
	char line[300] = "!vkmetal_test: ";
	size_t at = strlen(line);
	va_list ap;

	va_start(ap, format);
	vsnprintf(line + at, sizeof(line) - at, format, ap);
	va_end(ap);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
}

/* NativeMetalBridge.h, as far as it is used here; the self-test's result kept where a crash can still read it */
struct NmbSelftest {
	uint32_t stage, compute_bad, render_bad, import_bad, qc_functions, qc_kernels_ok, qc_kernels_failed, qc_pairs_ok,
	    qc_pairs_failed, reserved;
	char message[96];
};
static struct NmbSelftest selftest_out;

#define STDERR_LOG "/private/var/tmp/vkmetal_test.err"

/* what went to stderr (Rust's panic message, Mesa's log): into the kernel's log, its first lines and those that matter */
static void
say_stderr(void)
{
	FILE *f = fopen(STDERR_LOG, "r");
	char text[280];
	unsigned lines = 0;

	if (f == NULL) {
		return;
	}
	while (lines < 60 && fgets(text, sizeof(text), f) != NULL) {
		text[strcspn(text, "\n")] = 0;
		if (lines < 25 || strcasestr(text, "panic") || strcasestr(text, "error") || strcasestr(text, "fault") ||
		    strcasestr(text, "fail")) {
			say("stderr: %s", text);
			lines++;
		}
	}
	fclose(f);
}

/* a crash: where, as image+offset (for llvm-symbolizer on the host), and the frames above */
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
	if (selftest_out.stage != 0 || selftest_out.message[0] != 0) {
		say("(the self-test had said: stage %#x, compute %u wrong, render %u wrong, import %u wrong: %.96s)",
		    selftest_out.stage, selftest_out.compute_bad, selftest_out.render_bad, selftest_out.import_bad,
		    selftest_out.message);
	}
	say_address("pc", (uintptr_t)uc->uc_mcontext->__ss.__pc);
	say_address("lr", (uintptr_t)uc->uc_mcontext->__ss.__lr);
	for (int i = 0; i < 20 && fp != 0 && (fp & 7) == 0; i++) {
		uintptr_t *frame = (uintptr_t *)fp;

		say_address("frame", frame[1]);
		if (frame[0] <= fp) {
			break;
		}
		fp = frame[0];
	}
	say_stderr();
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

static double
now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

typedef uint32_t (*selftest_fn)(const char *, const char *, const uint8_t *, size_t, void (*)(uint32_t),
    struct NmbSelftest *);
typedef id (*library_with_air_fn)(const void *, size_t);

static void
marked(uint32_t step)
{
	say("selftest step %#x", step);
}

/* 1. the runtime alone */
static int
selftest(void *bundle, const char *qc_path)
{
	selftest_fn run = (selftest_fn)dlsym(bundle, "nmb_selftest");
	NSData *qc = qc_path ? [NSData dataWithContentsOfFile:@(qc_path)] : nil;
	struct NmbSelftest *o = &selftest_out;

	if (run == NULL) {
		say("FAILED: the bundle has no nmb_selftest");
		return 1;
	}
	double t0 = now_ms();
	uint32_t code = run("/redwood/lib/libvulkan_panfrost.dylib", "/private/var/tmp/vkmetal-cache", qc.bytes, qc.length,
	    marked, o);
	say("selftest %s in %.0f ms: stage %#x, compute %u of 1000 wrong, render %u of 64, import %u of 4096%s%.96s",
	    code == 0 ? "PASSED" : "FAILED", now_ms() - t0, o->stage, o->compute_bad, o->render_bad, o->import_bad,
	    o->message[0] ? ": " : "", o->message);
	if (qc != nil) {
		say("QuartzCore: %u functions; kernels %u made, %u failed; vertex+fragment pairs %u made, %u failed",
		    o->qc_functions, o->qc_kernels_ok, o->qc_kernels_failed, o->qc_pairs_ok, o->qc_pairs_failed);
	}
	return code != 0 || o->compute_bad || o->render_bad || o->import_bad;
}

/* 2. a compute through Metal */
static int
compute(id<MTLDevice> device, id<MTLLibrary> library)
{
	enum { COUNT = 1000 };
	NSError *error = nil;
	id<MTLFunction> function = [library newFunctionWithName:@"scale_and_offset"];
	id<MTLComputePipelineState> state = function ? [device newComputePipelineStateWithFunction:function error:&error] : nil;

	if (state == nil) {
		say("FAILED: compute pipeline: %s", function ? error.description.UTF8String : "no function scale_and_offset");
		return 1;
	}
	float in[COUNT], scale = 2.0f;

	for (int i = 0; i < COUNT; i++) {
		in[i] = i;
	}
	id<MTLBuffer> input = [device newBufferWithBytes:in length:sizeof(in) options:MTLResourceStorageModeShared];
	id<MTLBuffer> output = [device newBufferWithLength:sizeof(in) options:MTLResourceStorageModeShared];
	id<MTLCommandQueue> queue = [device newCommandQueue];
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];

	memset(output.contents, 0xee, sizeof(in));
	[enc setComputePipelineState:state];
	[enc setBuffer:input offset:0 atIndex:0];
	[enc setBuffer:output offset:0 atIndex:1];
	[enc setBytes:&scale length:sizeof(scale) atIndex:2];
	[enc dispatchThreads:MTLSizeMake(COUNT, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
	[enc endEncoding];
	double t0 = now_ms();
	[cb commit];
	[cb waitUntilCompleted];
	if (cb.status != MTLCommandBufferStatusCompleted) {
		say("FAILED: compute command buffer status %ld: %s", (long)cb.status, cb.error.description.UTF8String ?: "");
		return 1;
	}
	const float *v = output.contents;
	int wrong = 0, first = -1;

	for (int i = 0; i < COUNT; i++) {
		if (v[i] != 3.0f * i) {
			wrong++;
			first = first < 0 ? i : first;
		}
	}
	if (wrong) {
		say("FAILED: compute: %d of %d wrong, the first v[%d] = %g", wrong, COUNT, first, v[first]);
		return 1;
	}
	say("PASSED: Metal compute on the Mali, %d floats right (v[999] = %g), %.1f ms", COUNT, v[COUNT - 1], now_ms() - t0);
	return 0;
}

/* 3. a draw through Metal */
static int
draw(id<MTLDevice> device, id<MTLLibrary> library)
{
	enum { SIDE = 64 };
	NSError *error = nil;
	MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];

	pd.vertexFunction = [library newFunctionWithName:@"colored_vertex"];
	pd.fragmentFunction = [library newFunctionWithName:@"colored_fragment"];
	pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
	id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:pd error:&error];
	if (state == nil) {
		say("FAILED: render pipeline: %s", error.description.UTF8String ?: "?");
		return 1;
	}
	/* the quad over the top-left quarter, orange (1, 0.2, 0, 1) */
	const float positions[6][2] = { { -1, 1 }, { 0, 1 }, { -1, 0 }, { 0, 1 }, { 0, 0 }, { -1, 0 } };
	float colors[6][4];

	for (int i = 0; i < 6; i++) {
		colors[i][0] = 1, colors[i][1] = 0.2f, colors[i][2] = 0, colors[i][3] = 1;
	}
	MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
	                                                                              width:SIDE
	                                                                             height:SIDE
	                                                                          mipmapped:NO];
	td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	td.storageMode = MTLStorageModeShared;
	id<MTLTexture> target = [device newTextureWithDescriptor:td];
	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];

	pass.colorAttachments[0].texture = target;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
	id<MTLCommandQueue> queue = [device newCommandQueue];
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];

	[enc setRenderPipelineState:state];
	[enc setVertexBytes:positions length:sizeof(positions) atIndex:0];
	[enc setVertexBytes:colors length:sizeof(colors) atIndex:1];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
	[enc endEncoding];
	double t0 = now_ms();
	[cb commit];
	[cb waitUntilCompleted];
	if (cb.status != MTLCommandBufferStatusCompleted) {
		say("FAILED: render command buffer status %ld: %s", (long)cb.status, cb.error.description.UTF8String ?: "");
		return 1;
	}
	static uint8_t px[SIDE * SIDE * 4];

	[target getBytes:px bytesPerRow:SIDE * 4 fromRegion:MTLRegionMake2D(0, 0, SIDE, SIDE) mipmapLevel:0];
	int wrong = 0;

	for (int y = 0; y < SIDE; y++) {
		for (int x = 0; x < SIDE; x++) {
			const uint8_t *p = px + (y * SIDE + x) * 4;
			int in = x < SIDE / 2 && y < SIDE / 2;
			int ok = in ? p[0] == 255 && abs(p[1] - 51) <= 1 && p[2] == 0 : p[0] == 0 && p[1] == 0 && p[2] == 255;

			wrong += !(ok && p[3] == 255);
		}
	}
	say("pixels: (8,8) %u %u %u %u, (40,40) %u %u %u %u", px[(8 * SIDE + 8) * 4], px[(8 * SIDE + 8) * 4 + 1],
	    px[(8 * SIDE + 8) * 4 + 2], px[(8 * SIDE + 8) * 4 + 3], px[(40 * SIDE + 40) * 4], px[(40 * SIDE + 40) * 4 + 1],
	    px[(40 * SIDE + 40) * 4 + 2], px[(40 * SIDE + 40) * 4 + 3]);
	if (wrong) {
		say("FAILED: draw: %d of %d pixels wrong", wrong, SIDE * SIDE);
		return 1;
	}
	say("PASSED: Metal draw on the Mali, all %d pixels right, %.1f ms", SIDE * SIDE, now_ms() - t0);
	return 0;
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		const char *mode = argc > 1 ? argv[1] : "metal";
		const char *air_path = argc > 2 ? argv[2] : "/redwood/share/vkmetal_examples.air";
		const char *qc_path = argc > 2 ? argv[2] : NULL;
		catch_crashes();
		unlink(STDERR_LOG);
		freopen(STDERR_LOG, "a", stderr);
		setvbuf(stderr, NULL, _IONBF, 0);
		setenv("RUST_BACKTRACE", "1", 0);
		setenv("MESA_LOG_FILE", STDERR_LOG, 0);
		void *bundle = dlopen(kBundle, RTLD_NOW | RTLD_GLOBAL);

		if (bundle == NULL) {
			say("FAILED to load %s: %s", kBundle, dlerror());
			return 1;
		}
		/* 1 */
		if (strcmp(mode, "selftest") == 0) {
			int failed = selftest(bundle, qc_path);

			say_stderr();
			return failed;
		}
		/* 2 */
		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		if (device == nil) {
			say("FAILED: MTLCreateSystemDefaultDevice() is nil (metal_props on RedwoodVkMetal? boot-arg metal=1?)");
			return 1;
		}
		say("Metal device '%s' (%s)", device.name.UTF8String, object_getClassName(device));
		library_with_air_fn with_air = (library_with_air_fn)dlsym(bundle, "native_bridge_metal_library_with_air");
		NSData *air = [NSData dataWithContentsOfFile:@(air_path)];
		id<MTLLibrary> library = with_air && air ? with_air(air.bytes, air.length) : nil;
		if (library == nil) {
			say("FAILED: no library from %s (%s)", air_path, with_air ? "the frontend refused it" : "no entry point");
			return 1;
		}
		say("library: %s", [[library functionNames] componentsJoinedByString:@" "].UTF8String);
		int failed = compute(device, library);
		/* 3 */
		failed |= draw(device, library);
		say(failed ? "FAILED (see above)" : "PASSED: Metal over Vulkan works on the Mali");
		return failed;
	}
}
