/*
 * RedwoodVkMetal: Metal on the Mali-G57 through Vulkan (tools/mk-metal2vk.sh). The bundle's principal class, what
 * Metal's discovery opens (IOAcceleratorES -> MetalPluginName -> <name>.bundle -> MetalPluginClassName ->
 * -initWithAcceleratorPort:); the device it returns is the frontend's (NativeBridgeMetalFrontend.mm, an _MTLDevice
 * over the metal2vulkan runtime) opened on PanVK (/redwood/lib/libvulkan_panfrost.dylib, VULKAN=1).
 *
 * Which processes get it: /redwood/etc/vkmetal.clients, if there, one program name a line ("*" any); without the file,
 * every process that asks. A process refused gets nil, and Metal goes on as if there were no GPU.
 *
 * What it says goes into the kernel's log ("vkmetal: ...", kern.redwood.say), kept: the device opened or why not, and
 * the frontend's first problem (an unimplemented call, a refused one).
 */
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "NativeBridgeMetalFrontend.h"

extern "C" const char *nmb_last_error(void);

static const char kPanvk[] = "/redwood/lib/libvulkan_panfrost.dylib";
static const char kClients[] = "/redwood/etc/vkmetal.clients";
static const char kCache[] = "/private/var/tmp/vkmetal-cache";

static void
say(const char *format, ...)
{
	char line[300];
	int at = snprintf(line, sizeof(line), "!vkmetal: [%s %d] ", getprogname(), getpid());
	va_list ap;

	va_start(ap, format);
	vsnprintf(line + at, sizeof(line) - at, format, ap);
	va_end(ap);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
}

/* the frontend's unimplemented calls: the first ten of a process, by name */
static void
missing(const char *cls, const char *sel)
{
	static int told;

	if (told++ < 10) {
		say("unimplemented [%s %s]", cls ? cls : "?", sel ? sel : "?");
	}
}

static void
problem(const char *what)
{
	say("first problem: %s", what ? what : "?");
}

/* whether this process is one of the clients the file names (or the file is not there) */
static bool
wanted(void)
{
	FILE *f = fopen(kClients, "r");
	char name[128];
	bool yes = false;

	if (f == NULL) {
		return true;
	}
	while (!yes && fgets(name, sizeof(name), f) != NULL) {
		name[strcspn(name, "\r\n \t")] = 0;
		yes = strcmp(name, "*") == 0 || strcmp(name, getprogname()) == 0;
	}
	fclose(f);
	return yes;
}

@interface RedwoodVkMetalDevice : NSObject
- (id)initWithAcceleratorPort:(io_registry_entry_t)port;
@end

@implementation RedwoodVkMetalDevice

/* (Metal asks whether the class it got is an _MTLDevice's; the object it then receives is the frontend's, which is) */
+ (BOOL)isSubclassOfClass:(Class)other
{
	Class base = objc_getClass("_MTLDevice");

	return (base != Nil && other == base) || [super isSubclassOfClass:other];
}

- (id)initWithAcceleratorPort:(io_registry_entry_t)port
{
	uint64_t registry = 0;

	if (!wanted()) {
		return nil;
	}
	/* PanVK on v9 is not conformant, and says so unless told it is wanted all the same; Vulkan 1.2 is what the
	 * runtime is written against; a shader cache it can do without; shaders compiled on the thread that asks */
	setenv("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 1);
	setenv("METAL2VULKAN_SHADER_CACHE_OPTIONAL", "1", 1);
	setenv("METAL2VULKAN_COMPILE_ON_ASKING_THREAD", "1", 1);
	setenv("CA_DISABLE_FRAMEBUFFER_COMPRESSION", "1", 1);
	mkdir(kCache, 0777);
	if (port != MACH_PORT_NULL) {
		IORegistryEntryGetRegistryEntryID(port, &registry);
	}
	native_bridge_metal_problem_hook = problem;
	id device = native_bridge_metal_open(kPanvk, kCache, registry, missing);
	if (device == nil) {
		const char *why = nmb_last_error();

		say("no device: %s", why ? why : "(no reason given)");
		return nil;
	}
	say("device '%s' opened on PanVK", [[device name] UTF8String] ?: "?");
	return device;
}

@end
