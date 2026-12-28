/*
 * libredwood-appgl.dylib: OpenGL ES for an application (a game), by Mesa on the phone's GPU.
 *
 * iOS's own OpenGLES.framework needs the GPU driver of an iPhone, which this system does not have:
 * an application's +[EAGLContext alloc] -initWithAPI: gets nil, glGetString() gives NULL, and a game
 * that reads the GPU's name (GeometryJump: glGetString(GL_VENDOR) into a std::string) dies in strlen.
 * The window server's OpenGL ES (src/eagl.c, inside backboardd) stands in front of Apple's library for
 * CoreAnimation alone; this does the same for an application, in another way:
 *
 *   - every gl* function an image of the application imports (its executable, its own frameworks and
 *     dylibs; not the system's) is bound again to Mesa's own (libOSMesa), so that a call goes straight
 *     to Mesa without Apple's dispatch, which would look for a context Apple made; the few functions of
 *     Apple's that Mesa does not have (glResolveMultisampleFramebufferAPPLE, ...) to stand-ins here,
 *     and any other to a function that does nothing (said once in the log, not a crash);
 *   - EAGLContext: -initWithAPI:[sharegroup:|properties:] make an OSMesa context of OpenGL ES 2 or 3,
 *     +setCurrentContext: makes it the calling thread's, +currentContext tells which;
 *   - -renderbufferStorage:GL_RENDERBUFFER fromDrawable:layer gives the renderbuffer bound storage of
 *     the layer's size in pixels (bounds x contentsScale), and -presentRenderbuffer: reads what was
 *     drawn into it back (glReadPixels), turned the right way up, into one of two IOSurfaces, which
 *     becomes the layer's contents: the window server shows it like any other picture.
 *
 * The copy costs a few milliseconds a frame (the price of a first version that is simply right); the
 * next step would be the renderbuffer made of the IOSurface itself (OES_EGL_image, as eagl.c does).
 *
 * build.sh: APPGL="Name ..." builds this and starts those programs with it (the process names, as ps
 * shows them). Boot-arg appgl=0: present but doing nothing. Lines in the log: "appgl:".
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdarg.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>

/* ---- the log ----------------------------------------------------------------------------------------- */

static void
say(int kept, const char *format, ...)
{
	char line[200];
	va_list list;
	int n;

	n = snprintf(line, sizeof(line), "%sappgl: ", kept ? "!" : "");
	va_start(list, format);
	vsnprintf(line + n, sizeof(line) - n, format, list);
	va_end(list);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
}

/* ---- Mesa (OSMesa with an OpenGL ES profile, tools/mesa/osmesa-es-profile.patch) ----------------------- */

#define OSMESA_RGBA                     0x1908
#define OSMESA_FORMAT                   0x22
#define OSMESA_DEPTH_BITS               0x30
#define OSMESA_STENCIL_BITS             0x31
#define OSMESA_PROFILE                  0x33
#define OSMESA_CONTEXT_MAJOR_VERSION    0x36
#define OSMESA_CONTEXT_MINOR_VERSION    0x37
#define OSMESA_ES_PROFILE               0x38

typedef struct osmesa_context *OSMesaContext;
extern OSMesaContext OSMesaCreateContextAttribs(const int *attributes, OSMesaContext share);
extern unsigned char OSMesaMakeCurrent(OSMesaContext context, void *buffer, unsigned type, int width, int height);
extern void OSMesaDestroyContext(OSMesaContext context);
extern void (*OSMesaGetProcAddress(const char *name))(void);

typedef unsigned GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef unsigned char GLubyte;

#define GL_UNSIGNED_BYTE                0x1401
#define GL_RGBA                         0x1908
#define GL_BGRA_EXT                     0x80e1
#define GL_RGBA8_OES                    0x8058
#define GL_VENDOR                       0x1f00
#define GL_RENDERER                     0x1f01
#define GL_VERSION                      0x1f02
#define GL_FRAMEBUFFER                  0x8d40
#define GL_READ_FRAMEBUFFER             0x8ca8
#define GL_DRAW_FRAMEBUFFER             0x8ca9
#define GL_FRAMEBUFFER_BINDING          0x8ca6
#define GL_VIEWPORT                     0x0ba2
#define GL_SCISSOR_BOX                  0x0c10
#define GL_READ_FRAMEBUFFER_BINDING     0x8caa
#define GL_RENDERBUFFER                 0x8d41
#define GL_RENDERBUFFER_BINDING         0x8ca7
#define GL_COLOR_ATTACHMENT0            0x8ce0
#define GL_COLOR_BUFFER_BIT             0x4000
#define GL_NEAREST                      0x2600
#define GL_PACK_ALIGNMENT               0x0d05
#define GL_PACK_ROW_LENGTH              0x0d02

extern const GLubyte *glGetString(GLenum);
extern GLenum glGetError(void);
extern void glGetIntegerv(GLenum, GLint *);
extern void glBindFramebuffer(GLenum, GLuint);
extern void glViewport(GLint, GLint, GLsizei, GLsizei);
extern void glScissor(GLint, GLint, GLsizei, GLsizei);
extern void glBindRenderbuffer(GLenum, GLuint);
extern void glGenFramebuffers(GLsizei, GLuint *);
extern void glDeleteFramebuffers(GLsizei, const GLuint *);
extern void glFramebufferRenderbuffer(GLenum, GLenum, GLenum, GLuint);
extern void glRenderbufferStorage(GLenum, GLenum, GLsizei, GLsizei);
extern void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
extern void glPixelStorei(GLenum, GLint);
extern void glFinish(void);
extern void glGenTextures(GLsizei, GLuint *);
extern void glDeleteTextures(GLsizei, const GLuint *);
extern void glBindTexture(GLenum, GLuint);
extern void glFramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint);
extern void glGetFramebufferAttachmentParameteriv(GLenum, GLenum, GLenum, GLint *);
#define APPGL_TEXTURE_2D                0x0de1
#define APPGL_TEXTURE_BINDING_2D        0x8069
#define APPGL_ATTACHMENT_OBJECT_TYPE    0x8cd0
#define APPGL_ATTACHMENT_OBJECT_NAME    0x8cd1
extern void glFlush(void);

/* ---- contexts and the layers drawn into ------------------------------------------------------------------ */

struct drawable {
	GLuint renderbuffer, framebuffer;       /* the application's renderbuffer; ours, to read it back */
	GLsizei width, height;
	id layer;
	id sublayer;                            /* ours, over the layer: what is shown (a CAEAGLLayer's own contents are not) */
	IOSurfaceRef surfaces[2];
	unsigned next;
	uint32_t *pixels;                       /* glReadPixels lands here, bottom row first */
	unsigned frames;
	int zero;                               /* drawn straight into the surfaces (no read back) */
	GLuint textures[2];                     /* the surfaces as textures */
	GLuint attached;                        /* the application's framebuffer the texture is on */
	unsigned stalls;                        /* frames the GPU took over 300 ms on (a surface's memory taken away) */
};

struct context {
	id object;
	unsigned long api;
	OSMesaContext mesa;
	id sharegroup;
	struct drawable drawables[4];
	unsigned char window[16 * 16 * 4];
};

static struct context *contexts[32];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static __thread struct context *current;
static int read_bgra = -1;              /* glReadPixels in GL_BGRA_EXT works (no swizzle here) */
static int off;
static unsigned draws_in_frame;          /* draws since the last frame written down */
static int copy_only;                   /* boot-arg appgl_copy=1: always read back (the old way) */
static int divisor = 1;                 /* boot-arg appgl_div=N: the drawable is the layer's pixels / N (the read back is the cost) */

static struct context *
context_of(id object)
{
	struct context *c = NULL;

	pthread_mutex_lock(&lock);
	for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
		if (contexts[i] != NULL && contexts[i]->object == object) {
			c = contexts[i];
		}
	}
	pthread_mutex_unlock(&lock);
	return c;
}

static int
make_current(struct context *c)
{
	current = c;
	if (c == NULL) {
		return OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
	}
	return OSMesaMakeCurrent(c->mesa, c->window, GL_UNSIGNED_BYTE, 16, 16);
}

static id
init_context(id self, unsigned long api, id sharegroup)
{
	struct context *c, *share = NULL;
	unsigned place = 0;
	int attributes[] = {
		OSMESA_FORMAT, OSMESA_RGBA, OSMESA_DEPTH_BITS, 24, OSMESA_STENCIL_BITS, 8,
		OSMESA_PROFILE, OSMESA_ES_PROFILE, OSMESA_CONTEXT_MAJOR_VERSION, 3, OSMESA_CONTEXT_MINOR_VERSION, 0,
		0
	};

	if (api < 2 || api > 3) {
		say(1, "OpenGL ES %lu asked for: only 2 and 3 are had\n", api);
		return nil;
	}
	if (sharegroup != nil) {
		pthread_mutex_lock(&lock);
		for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
			if (contexts[i] != NULL && contexts[i]->sharegroup == sharegroup) {
				share = contexts[i];
			}
		}
		pthread_mutex_unlock(&lock);
	}
	if ((c = calloc(1, sizeof(*c))) == NULL ||
	    (c->mesa = OSMesaCreateContextAttribs(attributes, share ? share->mesa : NULL)) == NULL) {
		say(1, "Mesa gives no OpenGL ES %lu context\n", api);
		free(c);
		return nil;
	}
	c->object = self;
	c->api = api;
	c->sharegroup = share ? share->sharegroup :
	    ((id (*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)((id)objc_getClass("NSObject"),
	    sel_registerName("alloc")), sel_registerName("init"));
	if (share) {
		((id (*)(id, SEL))objc_msgSend)(c->sharegroup, sel_registerName("retain"));
	}
	pthread_mutex_lock(&lock);
	while (place < sizeof(contexts) / sizeof(contexts[0]) && contexts[place] != NULL) {
		place++;
	}
	if (place < sizeof(contexts) / sizeof(contexts[0])) {
		contexts[place] = c;
	}
	pthread_mutex_unlock(&lock);
	if (place == sizeof(contexts) / sizeof(contexts[0])) {
		OSMesaDestroyContext(c->mesa);
		free(c);
		return nil;
	}
	{
		struct context *was = current;

		make_current(c);
		say(1, "an OpenGL ES %lu context (made as 3)%s: %s; %s\n", api, share ? " (sharing)" : "",
		    (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER));
		make_current(was);
	}
	return self;
}

static id
my_initWithAPI(id self, SEL selector, unsigned long api)
{
	(void)selector;
	return init_context(self, api, nil);
}

static id
my_initWithAPI_sharegroup(id self, SEL selector, unsigned long api, id sharegroup)
{
	(void)selector;
	return init_context(self, api, sharegroup);
}

static id
my_initWithAPI_properties(id self, SEL selector, unsigned long api, id properties)
{
	(void)selector;
	(void)properties;
	return init_context(self, api, nil);
}

static unsigned long
my_API(id self, SEL selector)
{
	struct context *c = context_of(self);

	(void)selector;
	return c ? c->api : 0;
}

static id
my_sharegroup(id self, SEL selector)
{
	struct context *c = context_of(self);

	(void)selector;
	return c ? c->sharegroup : nil;
}

static BOOL
my_multiThreaded(id self, SEL selector)
{
	(void)self;
	(void)selector;
	return NO;
}

static void
my_setMultiThreaded(id self, SEL selector, BOOL on)
{
	(void)self;
	(void)selector;
	(void)on;
}

static BOOL
my_setCurrentContext(id class, SEL selector, id object)
{
	struct context *c = object ? context_of(object) : NULL;

	(void)class;
	(void)selector;
	if (object != nil && c == NULL) {
		return NO;
	}
	return make_current(c) ? YES : NO;
}

static id
my_currentContext(id class, SEL selector)
{
	(void)class;
	(void)selector;
	return current ? current->object : nil;
}

static struct { GLuint framebuffer, renderbuffer; } attachments[16];   /* the application's colour attachments */

static void
attachment_note(GLuint framebuffer, GLuint renderbuffer)
{
	unsigned free_one = 16;

	for (unsigned i = 0; i < 16; i++) {
		if (attachments[i].framebuffer == framebuffer) {
			attachments[i].renderbuffer = renderbuffer;
			return;
		}
		if (attachments[i].framebuffer == 0 && free_one == 16) {
			free_one = i;
		}
	}
	if (free_one < 16) {
		attachments[free_one].framebuffer = framebuffer;
		attachments[free_one].renderbuffer = renderbuffer;
	}
}

static void
drawable_free(struct drawable *d)
{
	if (d->zero && d->attached != 0) {
		/* the renderbuffer goes back on the framebuffer before the surfaces go; the GPU must be done with them */
		GLint bound = 0;

		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
		glBindFramebuffer(GL_FRAMEBUFFER, d->attached);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, d->renderbuffer);
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)bound);
	}
	if (d->zero) {
		glFinish();
	}
	if (d->framebuffer != 0) {
		glDeleteFramebuffers(1, &d->framebuffer);
	}
	if (d->textures[0] != 0) {
		glDeleteTextures(2, d->textures);
	}
	for (unsigned i = 0; i < 2; i++) {
		/* the compositor may still show (read) it: let it go only some drawables later */
		static IOSurfaceRef graveyard[8];
		static unsigned grave;

		if (d->surfaces[i] != NULL) {
			if (graveyard[grave] != NULL) {
				CFRelease(graveyard[grave]);
			}
			graveyard[grave] = d->surfaces[i];
			grave = (grave + 1) % 8;
		}
	}
	if (d->sublayer != nil) {
		((void (*)(id, SEL))objc_msgSend)(d->sublayer, sel_registerName("removeFromSuperlayer"));
		((void (*)(id, SEL))objc_msgSend)(d->sublayer, sel_registerName("release"));
	}
	if (d->layer != nil) {
		((void (*)(id, SEL))objc_msgSend)(d->layer, sel_registerName("release"));
	}
	free(d->pixels);
	memset(d, 0, sizeof(*d));
}

static void apply_view(void);

static IOSurfaceRef
surface_new(GLsizei width, GLsizei height)
{
	int w = width, h = height, bpe = 4, format = 'BGRA';
	CFNumberRef numbers[4] = {
		CFNumberCreate(NULL, kCFNumberIntType, &w), CFNumberCreate(NULL, kCFNumberIntType, &h),
		CFNumberCreate(NULL, kCFNumberIntType, &bpe), CFNumberCreate(NULL, kCFNumberIntType, &format),
	};
	const void *keys[4] = { kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat };
	CFDictionaryRef properties = CFDictionaryCreate(NULL, keys, (const void **)numbers, 4,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	IOSurfaceRef surface = IOSurfaceCreate(properties);

	CFRelease(properties);
	for (unsigned i = 0; i < 4; i++) {
		CFRelease(numbers[i]);
	}
	return surface;
}

typedef struct { double x, y, width, height; } rect;
typedef struct { double a, b, c, d, tx, ty; } transform;

static void
zero_attach(struct drawable *d, GLuint framebuffer)
{
	GLint bound = 0;

	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
	if ((GLuint)bound != framebuffer) {
		glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	}
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, APPGL_TEXTURE_2D, d->textures[d->next], 0);
	if ((GLuint)bound != framebuffer) {
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)bound);
	}
	d->attached = framebuffer;
}

/* the surfaces become textures the game draws into; on failure the read back stays */
static void
zero_setup(struct drawable *d)
{
	static void (*image_target)(GLenum, void *);
	GLint texture = 0, framebuffer = 0, type = 0, name = 0;
	GLenum error;

	if (image_target == NULL) {
		image_target = (void (*)(GLenum, void *))OSMesaGetProcAddress("glEGLImageTargetTexture2DOES");
	}
	if (image_target == NULL) {
		say(1, "zero copy: no glEGLImageTargetTexture2DOES, reading back\n");
		return;
	}
	glGetIntegerv(APPGL_TEXTURE_BINDING_2D, &texture);
	glGetError();
	glGenTextures(2, d->textures);
	for (unsigned i = 0; i < 2; i++) {
		glBindTexture(APPGL_TEXTURE_2D, d->textures[i]);
		image_target(APPGL_TEXTURE_2D, (void *)(uintptr_t)IOSurfaceGetID(d->surfaces[i]));
	}
	glBindTexture(APPGL_TEXTURE_2D, (GLuint)texture);
	if (d->zero) {
		return;                         /* made again after a stall: the caller attaches */
	}
	if ((error = glGetError()) != 0) {
		say(1, "zero copy: the surfaces are not textures (error 0x%x), reading back\n", error);
		glDeleteTextures(2, d->textures);
		d->textures[0] = d->textures[1] = 0;
		return;
	}
	d->zero = 1;
	/* already on the bound framebuffer? (storage after the attachment) */
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
	if (framebuffer != 0 && framebuffer != (GLint)d->framebuffer) {
		glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, APPGL_ATTACHMENT_OBJECT_TYPE, &type);
		glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, APPGL_ATTACHMENT_OBJECT_NAME, &name);
		if (type == GL_RENDERBUFFER && (GLuint)name == d->renderbuffer) {
			zero_attach(d, (GLuint)framebuffer);
		}
	}
	for (unsigned i = 0; i < 16 && d->attached == 0; i++) {
		if (attachments[i].framebuffer != 0 && attachments[i].renderbuffer == d->renderbuffer) {
			zero_attach(d, attachments[i].framebuffer);
		}
	}
	glGetError();
	say(1, "zero copy: on (textures %u and %u, framebuffer %u)\n", d->textures[0], d->textures[1], d->attached);
}

static BOOL
my_renderbufferStorage(id self, SEL selector, GLenum target, id layer)
{
	struct context *c = context_of(self);
	struct drawable *d = NULL;
	GLint renderbuffer = 0, framebuffer = 0;
	rect bounds;
	double scale;

	(void)selector;
	if (c == NULL || target != GL_RENDERBUFFER) {
		return NO;
	}
	if (current != c) {
		make_current(c);
	}
	glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
	for (unsigned i = 0; i < 4 && d == NULL; i++) {
		if (c->drawables[i].renderbuffer == (GLuint)renderbuffer && renderbuffer != 0) {
			d = &c->drawables[i];
			drawable_free(d);
		}
	}
	for (unsigned i = 0; i < 4 && d == NULL; i++) {
		if (c->drawables[i].renderbuffer == 0) {
			d = &c->drawables[i];
		}
	}
	if (d == NULL || renderbuffer == 0) {
		return NO;
	}
	if (layer == nil) {
		return YES;                     /* the storage let go of */
	}
	bounds = ((rect (*)(id, SEL))objc_msgSend)(layer, sel_registerName("bounds"));
	scale = ((double (*)(id, SEL))objc_msgSend)(layer, sel_registerName("contentsScale"));
	d->width = (GLsizei)(bounds.width * scale / divisor + 0.5);
	d->height = (GLsizei)(bounds.height * scale / divisor + 0.5);
	if (d->width <= 0 || d->height <= 0) {
		say(1, "a layer of no size (%gx%g x %g)\n", bounds.width, bounds.height, scale);
		return NO;
	}
	d->renderbuffer = (GLuint)renderbuffer;
	d->layer = ((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("retain"));
	{
		Class transaction = objc_getClass("CATransaction");
		rect frame = { 0, 0, bounds.width, bounds.height };

		d->sublayer = ((id (*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)((id)objc_getClass("CALayer"),
		    sel_registerName("alloc")), sel_registerName("init"));
		((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("begin"));
		((void (*)(id, SEL, BOOL))objc_msgSend)((id)transaction, sel_registerName("setDisableActions:"), YES);
		((void (*)(id, SEL, rect))objc_msgSend)(d->sublayer, sel_registerName("setFrame:"), frame);
		/* a game's alpha is not meant to show what is behind it (CAEAGLLayer is opaque by default) */
		((void (*)(id, SEL, BOOL))objc_msgSend)(d->sublayer, sel_registerName("setOpaque:"), YES);
		((void (*)(id, SEL, id))objc_msgSend)(layer, sel_registerName("addSublayer:"), d->sublayer);
		((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("commit"));
	}
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, d->width, d->height);
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
	glGenFramebuffers(1, &d->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, d->framebuffer);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, d->renderbuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)framebuffer);
	d->surfaces[0] = surface_new(d->width, d->height);
	d->surfaces[1] = surface_new(d->width, d->height);
	d->pixels = malloc((size_t)d->width * d->height * 4);
	if (d->surfaces[0] == NULL || d->surfaces[1] == NULL || d->pixels == NULL) {
		say(1, "no memory for a %dx%d drawable\n", d->width, d->height);
		drawable_free(d);
		return NO;
	}
	say(1, "renderbuffer %u is a layer of %dx%d pixels (%gx%g points x %g)\n", d->renderbuffer, d->width, d->height,
	    bounds.width, bounds.height, scale);
	/* appgl_div: a viewport the game set before this drawable was a layer's (its menu) is divided from now on */
	if (divisor > 1) {
		apply_view();
	}
	if (!copy_only) {
		zero_setup(d);
	}
	return YES;
}

static uint64_t
now_us(void)
{
	static mach_timebase_info_data_t base;

	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	return mach_absolute_time() * base.numer / base.denom / 1000;
}

static BOOL
my_presentRenderbuffer(id self, SEL selector, GLenum target)
{
	struct context *c = context_of(self);
	struct drawable *d = NULL;
	GLint renderbuffer = 0, framebuffer = 0, read_framebuffer = 0;
	IOSurfaceRef surface;
	uint8_t *base;
	size_t row;
	uint64_t began = now_us(), read;
	Class transaction = objc_getClass("CATransaction");

	(void)selector;
	(void)target;
	if (c == NULL) {
		return NO;
	}
	if (current != c) {
		make_current(c);
	}
	glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
	for (unsigned i = 0; i < 4; i++) {
		if (c->drawables[i].renderbuffer != 0 &&
		    (d == NULL || c->drawables[i].renderbuffer == (GLuint)renderbuffer)) {
			d = &c->drawables[i];
		}
	}
	if (d == NULL || d->layer == nil) {
		return NO;
	}
	if (d->zero && d->attached != 0) {
		glFinish();
		read = now_us();
		if (read - began > 300000) {
			/* the GPU faulted on a surface whose memory was taken away from under it: make the textures again */
			GLint bound = 0;

			d->stalls++;
			glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
			glBindFramebuffer(GL_FRAMEBUFFER, d->attached);
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, d->renderbuffer);
			glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)bound);
			glDeleteTextures(2, d->textures);
			d->textures[0] = d->textures[1] = 0;
			if (d->stalls > 3) {
				transform same = { 1, 0, 0, 1, 0, 0 };

				d->zero = 0;
				((void (*)(id, SEL, transform))objc_msgSend)(d->sublayer, sel_registerName("setAffineTransform:"), same);
				say(1, "zero copy: %u stalls, reading back from now on\n", d->stalls);
				return YES;
			}
			zero_setup(d);
			zero_attach(d, d->attached);
			glGetError();
			say(1, "zero copy: frame %u took %llu ms; textures made again (%u and %u)\n", d->frames,
			    (unsigned long long)(read - began) / 1000, d->textures[0], d->textures[1]);
			return YES;
		}
		surface = d->surfaces[d->next];
		d->next ^= 1;
		zero_attach(d, d->attached);
		((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("begin"));
		((void (*)(id, SEL, BOOL))objc_msgSend)((id)transaction, sel_registerName("setDisableActions:"), YES);
		if (d->frames == 0) {
			transform flip = { 1, 0, 0, -1, 0, 0 };     /* gl's rows go bottom up; the layer turns them */

			((void (*)(id, SEL, transform))objc_msgSend)(d->sublayer, sel_registerName("setAffineTransform:"), flip);
		}
		((void (*)(id, SEL, id))objc_msgSend)(d->sublayer, sel_registerName("setContents:"), nil);
		((void (*)(id, SEL, id))objc_msgSend)(d->sublayer, sel_registerName("setContents:"), (id)surface);
		((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("commit"));
		((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("flush"));
		d->frames++;
		if (d->frames <= 3 || d->frames % 100 == 0) {
			static uint64_t last;
			static unsigned last_frames;
			uint32_t middle;
			uint64_t t = now_us();

			IOSurfaceLock(surface, 1, NULL);
			base = IOSurfaceGetBaseAddress(surface);
			middle = *(uint32_t *)(base + (size_t)(d->height / 2) * IOSurfaceGetBytesPerRow(surface) + (size_t)(d->width / 2) * 4);
			IOSurfaceUnlock(surface, 1, NULL);
			say(1, "frame %u of %dx%d (zero copy): finish %llu us, present %llu us; middle %08x; %u draws; %.1f fps\n",
			    d->frames, d->width, d->height, (unsigned long long)(read - began), (unsigned long long)(t - read), middle,
			    draws_in_frame, last != 0 && t > last ? (d->frames - last_frames) * 1e6 / (double)(t - last) : 0.0);
			last = t;
			last_frames = d->frames;
		}
		draws_in_frame = 0;
		return YES;
	}
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_framebuffer);
	glGetError();
	glBindFramebuffer(GL_FRAMEBUFFER, d->framebuffer);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	if (read_bgra != 0) {
		glReadPixels(0, 0, d->width, d->height, GL_BGRA_EXT, GL_UNSIGNED_BYTE, d->pixels);
		if (read_bgra < 0) {
			read_bgra = glGetError() == 0;
			say(1, "pixels read back as %s\n", read_bgra ? "BGRA (as they are shown)" : "RGBA, turned to BGRA here");
		}
	}
	if (read_bgra == 0) {
		glReadPixels(0, 0, d->width, d->height, GL_RGBA, GL_UNSIGNED_BYTE, d->pixels);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)framebuffer);
	if (read_framebuffer != framebuffer) {
		glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_framebuffer);
	}
	read = now_us();

	surface = d->surfaces[d->next];
	d->next ^= 1;
	IOSurfaceLock(surface, 0, NULL);
	base = IOSurfaceGetBaseAddress(surface);
	row = IOSurfaceGetBytesPerRow(surface);
	for (GLsizei y = 0; y < d->height; y++) {
		const uint32_t *from = d->pixels + (size_t)(d->height - 1 - y) * d->width;
		uint32_t *to = (uint32_t *)(base + (size_t)y * row);

		if (read_bgra) {
			memcpy(to, from, (size_t)d->width * 4);
		} else {
			for (GLsizei x = 0; x < d->width; x++) {
				uint32_t p = from[x];

				to[x] = (p & 0xff00ff00) | ((p >> 16) & 0xff) | ((p & 0xff) << 16);
			}
		}
	}
	IOSurfaceUnlock(surface, 0, NULL);

	((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("begin"));
	((void (*)(id, SEL, BOOL))objc_msgSend)((id)transaction, sel_registerName("setDisableActions:"), YES);
	((void (*)(id, SEL, id))objc_msgSend)(d->sublayer, sel_registerName("setContents:"), (id)surface);
	((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("commit"));
	((void (*)(id, SEL))objc_msgSend)((id)transaction, sel_registerName("flush"));

	d->frames++;
	if (!(d->frames <= 3 || d->frames % 100 == 0)) {
		draws_in_frame = 0;
	}
	if (d->frames <= 3 || d->frames % 100 == 0) {
		/* is anything drawn at all? the share of pixels that are not black, and the middle one */
		size_t lit = 0, all = (size_t)d->width * d->height;
		uint32_t middle = d->pixels[(size_t)(d->height / 2) * d->width + d->width / 2];

		for (size_t i = 0; i < all; i += 97) {
			lit += (d->pixels[i] & 0x00ffffff) != 0;
		}
		say(1, "frame %u of %dx%d: read %llu us, copy %llu us; %zu%% lit, middle %08x; %u draws\n", d->frames,
		    d->width, d->height, (unsigned long long)(read - began), (unsigned long long)(now_us() - read),
		    lit * 100 / (all / 97 + 1), middle, draws_in_frame);
	}
	draws_in_frame = (d->frames <= 3 || d->frames % 100 == 0) ? 0 : draws_in_frame;
	if (d->frames == 5) {
		/* where the picture goes: the layers, and whether they can be seen */
		id layer = d->layer;

		for (int depth = 0; layer != nil && depth < 6; depth++) {
			rect frame = ((rect (*)(id, SEL))objc_msgSend)(layer, sel_registerName("frame"));
			BOOL hidden = ((BOOL (*)(id, SEL))objc_msgSend)(layer, sel_registerName("isHidden"));
			float opacity = ((float (*)(id, SEL))objc_msgSend)(layer, sel_registerName("opacity"));
			unsigned long subs = ((unsigned long (*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)(layer,
			    sel_registerName("sublayers")), sel_registerName("count"));

			say(1, "layer %d: %s %gx%g at %g,%g hidden %d opacity %g, %lu sublayers\n", depth,
			    object_getClassName(layer), frame.width, frame.height, frame.x, frame.y, hidden, opacity, subs);
			layer = ((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("superlayer"));
		}
	}
	return YES;
}

static void
my_dealloc(id self, SEL selector)
{
	struct objc_super super = { self, class_getSuperclass(objc_getClass("EAGLContext")) };
	struct context *c = context_of(self);

	if (c != NULL) {
		struct context *was = current;

		make_current(c);
		for (unsigned i = 0; i < 4; i++) {
			if (c->drawables[i].renderbuffer != 0) {
				drawable_free(&c->drawables[i]);
			}
		}
		make_current(was == c ? NULL : was);
		pthread_mutex_lock(&lock);
		for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
			if (contexts[i] == c) {
				contexts[i] = NULL;
			}
		}
		pthread_mutex_unlock(&lock);
		OSMesaDestroyContext(c->mesa);
		if (c->sharegroup != nil) {
			((void (*)(id, SEL))objc_msgSend)(c->sharegroup, sel_registerName("release"));
		}
		free(c);
	}
	((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&super, selector);
}

/* ---- Apple's functions that Mesa has not, and the ones nobody has ---------------------------------------- */

static void
my_glResolveMultisampleFramebufferAPPLE(void)
{
	/* the read framebuffer (multisampled) into the draw one, both of the drawable's size */
	struct drawable *d = NULL;

	if (current != NULL) {
		for (unsigned i = 0; i < 4; i++) {
			if (current->drawables[i].renderbuffer != 0) {
				d = &current->drawables[i];
			}
		}
	}
	static void (*blit)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);

	if (blit == NULL) {
		blit = (void (*)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))
		    OSMesaGetProcAddress("glBlitFramebuffer");
	}
	{
		static unsigned said;
		GLint r = 0, w = 0;

		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &r);
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &w);
		if (said++ < 3) {
			say(1, "gl resolve: read framebuffer %d into %d, %dx%d\n", r, w, d ? d->width : 0, d ? d->height : 0);
		}
	}
	if (d != NULL && blit != NULL) {
		blit(0, 0, d->width, d->height, 0, 0, d->width, d->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	}
}

static void
my_glRenderbufferStorageMultisampleAPPLE(GLenum target, GLsizei samples, GLenum format, GLsizei width, GLsizei height)
{
	static void (*storage)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);

	if (storage == NULL) {
		storage = (void (*)(GLenum, GLsizei, GLenum, GLsizei, GLsizei))OSMesaGetProcAddress("glRenderbufferStorageMultisample");
	}
	if (storage != NULL) {
		glGetError();
		storage(target, samples, format, width, height);
		say(1, "gl multisampled storage %dx%d, %d samples, format 0x%x: error 0x%x\n", width, height, samples, format, glGetError());
	}
}

static void
my_glDiscardFramebufferEXT(GLenum target, GLsizei count, const GLenum *attachments)
{
	static void (*invalidate)(GLenum, GLsizei, const GLenum *);

	if (invalidate == NULL) {
		invalidate = (void (*)(GLenum, GLsizei, const GLenum *))OSMesaGetProcAddress("glInvalidateFramebuffer");
	}
	if (invalidate != NULL) {
		invalidate(target, count, attachments);
	}
}

/*
 * A context of OpenGL ES 3 is made even where 2 is asked for (init_context): Apple's ES 2 has multisampled
 * renderbuffers and READ/DRAW framebuffers (APPLE_framebuffer_multisample), Mesa's ES 2 has not, and a
 * game that draws into one (GeometryJump) shows nothing but its clear colour. In ES 3 the OES functions
 * of ES 2 that Mesa keeps for ES 2 alone are these:
 */
#define GL_BUFFER_SIZE                  0x8764
#define GL_MAP_WRITE_BIT                0x0002
#define GL_MAP_READ_BIT                 0x0001
#define GL_WRITE_ONLY_OES               0x88b9

static void *
my_glMapBufferOES(GLenum target, GLenum access)
{
	static void *(*map)(GLenum, long, long, GLbitfield);
	static void (*parameter)(GLenum, GLenum, GLint *);
	GLint size = 0;

	if (map == NULL) {
		map = (void *(*)(GLenum, long, long, GLbitfield))OSMesaGetProcAddress("glMapBufferRange");
		parameter = (void (*)(GLenum, GLenum, GLint *))OSMesaGetProcAddress("glGetBufferParameteriv");
	}
	if (map == NULL || parameter == NULL) {
		return NULL;
	}
	parameter(target, GL_BUFFER_SIZE, &size);
	return map(target, 0, size, access == GL_WRITE_ONLY_OES ? GL_MAP_WRITE_BIT : GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
}

static GLubyte
my_glUnmapBufferOES(GLenum target)
{
	static GLubyte (*unmap)(GLenum);

	if (unmap == NULL) {
		unmap = (GLubyte (*)(GLenum))OSMesaGetProcAddress("glUnmapBuffer");
	}
	return unmap ? unmap(target) : 0;
}

/* ---- what the game asks, written down where it goes wrong (lines "appgl: gl...") --------------------------- */

#define MESA(type, name) static __typeof__(type) name##_mesa; if (name##_mesa == NULL) name##_mesa = (type)OSMesaGetProcAddress(#name)
static unsigned said_lines;

static void
gl_said(const char *what, GLenum error)
{
	if (error != 0 && said_lines++ < 60) {
		say(1, "gl %s: error 0x%x\n", what, error);
	}
}

static void
my_glCompileShader(GLuint shader)
{
	MESA(void (*)(GLuint), glCompileShader);
	MESA(void (*)(GLuint, GLenum, GLint *), glGetShaderiv);
	MESA(void (*)(GLuint, GLsizei, GLsizei *, char *), glGetShaderInfoLog);
	GLint ok = 1;

	glCompileShader_mesa(shader);
	glGetShaderiv_mesa(shader, 0x8b81, &ok);
	if (!ok && said_lines++ < 60) {
		char log[160] = "";

		glGetShaderInfoLog_mesa(shader, sizeof(log), NULL, log);
		for (char *c = log; *c; c++) {
			if (*c == '\n') {
				*c = ' ';
			}
		}
		say(1, "gl shader %u does not compile: %s\n", shader, log);
	}
}

/*
 * Every "lowp" and "mediump" of a shader made "highp". Apple's compiler lets a uniform be mediump in one
 * stage and highp in the other; Mesa, which lowers mediump to 16 bits, refuses to link that ("uniform
 * `CC_PMatrix' declared as type `f16mat4' and type `mat4'": every program of cocos2d's), and then every
 * draw draws nothing. The Mali does full precision anyway; eagl.c does the same for CoreAnimation.
 */
static void
my_glShaderSource(GLuint shader, GLsizei count, const char *const *strings, const GLint *lengths)
{
	MESA(void (*)(GLuint, GLsizei, const char *const *, const GLint *), glShaderSource);
	size_t total = 0, at = 0;
	char *text;

	for (GLsizei i = 0; i < count; i++) {
		total += lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i]);
	}
	if ((text = malloc(total + 1)) == NULL) {
		glShaderSource_mesa(shader, count, strings, lengths);
		return;
	}
	for (GLsizei i = 0; i < count; i++) {
		size_t n = lengths && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i]);

		memcpy(text + at, strings[i], n);
		at += n;
	}
	text[at] = 0;
	{
		/* a new text, "highp" for each lowp/mediump that is a word of its own (at most 5/4 as long) */
		char *out = malloc(at * 2 + 1), *o = out;
		const char *p = text;

#define WORDCH(c) ((c) == '_' || ((c) >= 'a' && (c) <= 'z') || ((c) >= 'A' && (c) <= 'Z') || ((c) >= '0' && (c) <= '9'))
		if (out != NULL) {
			while (*p) {
				size_t n = strncmp(p, "mediump", 7) == 0 ? 7 : strncmp(p, "lowp", 4) == 0 ? 4 : 0;

				if (n && (p == text || !WORDCH(p[-1])) && !WORDCH(p[n])) {
					memcpy(o, "highp", 5);
					o += 5;
					p += n;
				} else {
					*o++ = *p++;
				}
			}
			*o = 0;
			free(text);
			text = out;
		}
#undef WORDCH
	}
	{
		const char *one = text;

		glShaderSource_mesa(shader, 1, &one, NULL);
	}
	free(text);
}

static void
my_glLinkProgram(GLuint program)
{
	MESA(void (*)(GLuint), glLinkProgram);
	MESA(void (*)(GLuint, GLenum, GLint *), glGetProgramiv);
	MESA(void (*)(GLuint, GLsizei, GLsizei *, char *), glGetProgramInfoLog);
	GLint ok = 1;

	glLinkProgram_mesa(program);
	glGetProgramiv_mesa(program, 0x8b82, &ok);
	if (!ok && said_lines++ < 60) {
		char log[160] = "";

		glGetProgramInfoLog_mesa(program, sizeof(log), NULL, log);
		say(1, "gl program %u does not link: %s\n", program, log);
	}
}

static void
my_glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void *p)
{
	MESA(void (*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *), glTexImage2D);
	char what[80];

	glGetError();
	glTexImage2D_mesa(target, level, internal, w, h, border, format, type, p);
	snprintf(what, sizeof(what), "glTexImage2D %dx%d internal 0x%x format 0x%x type 0x%x", w, h, internal, format, type);
	gl_said(what, glGetError());
}

static void
my_glCompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLint border, GLsizei size, const void *p)
{
	MESA(void (*)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *), glCompressedTexImage2D);
	char what[80];

	glGetError();
	glCompressedTexImage2D_mesa(target, level, internal, w, h, border, size, p);
	snprintf(what, sizeof(what), "glCompressedTexImage2D %dx%d format 0x%x", w, h, internal);
	gl_said(what, glGetError());
}

static GLenum
my_glCheckFramebufferStatus(GLenum target)
{
	MESA(GLenum (*)(GLenum), glCheckFramebufferStatus);
	GLenum status = glCheckFramebufferStatus_mesa(target);
	GLint bound = 0;

	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
	if (said_lines++ < 60) {
		say(1, "gl framebuffer %d (target 0x%x): status 0x%x%s\n", bound, target, status, status == 0x8cd5 ? " complete" : "");
	}
	return status;
}

static void
my_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
	MESA(void (*)(GLenum, GLsizei, GLenum, const void *), glDrawElements);
	draws_in_frame++;
	glDrawElements_mesa(mode, count, type, indices);
}

static void
my_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
	MESA(void (*)(GLenum, GLint, GLsizei), glDrawArrays);
	draws_in_frame++;
	glDrawArrays_mesa(mode, first, count);
}

/*
 * appgl_div=N: the drawable has 1/N of the layer's pixels, but the game still sets its viewport and scissor box for
 * the whole screen (Geometry Dash: 2436x1125 on a 1218x563 drawable, a quarter of the picture shown). The game's
 * values are kept as it gave them, given to Mesa divided while a framebuffer drawing into a layer is bound and as
 * they are on any other (a texture of the game's own), and handed back undivided by glGetIntegerv.
 */
static GLint app_viewport[4], app_scissor[4];
static int app_viewport_set, app_scissor_set;

/* is the bound framebuffer one that draws into a layer (a drawable's renderbuffer, or its zero-copy textures)? */
static int
bound_is_screen(void)
{
	struct context *c = current;
	GLint fb = 0;

	if (c == NULL) {
		return 0;
	}
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
	if (fb == 0) {
		return 0;
	}
	for (unsigned i = 0; i < 4; i++) {
		struct drawable *d = &c->drawables[i];

		if (d->renderbuffer == 0) {
			continue;
		}
		if ((GLuint)fb == d->framebuffer || (GLuint)fb == d->attached) {
			return 1;
		}
		for (unsigned k = 0; k < 16; k++) {
			if (attachments[k].framebuffer == (GLuint)fb && attachments[k].renderbuffer == d->renderbuffer) {
				return 1;
			}
		}
	}
	return 0;
}

static void
apply_view(void)
{
	int n = divisor > 1 && bound_is_screen() ? divisor : 1;

	if (app_viewport_set) {
		glViewport(app_viewport[0] / n, app_viewport[1] / n, app_viewport[2] / n, app_viewport[3] / n);
	}
	if (app_scissor_set) {
		glScissor(app_scissor[0] / n, app_scissor[1] / n, app_scissor[2] / n, app_scissor[3] / n);
	}
}

static void
my_glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
	app_viewport[0] = x, app_viewport[1] = y, app_viewport[2] = width, app_viewport[3] = height;
	app_viewport_set = 1;
	{
		static unsigned said;
		GLint fb = 0;

		if (said++ < 8) {
			glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
			say(1, "gl glViewport(%d, %d, %d, %d) on framebuffer %d: %s\n", x, y, width, height, fb,
			    divisor > 1 && bound_is_screen() ? "a layer's, divided" : "as it is");
		}
	}
	if (divisor > 1) {
		apply_view();
	} else {
		glViewport(x, y, width, height);
	}
}

static void
my_glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
	app_scissor[0] = x, app_scissor[1] = y, app_scissor[2] = width, app_scissor[3] = height;
	app_scissor_set = 1;
	if (divisor > 1) {
		apply_view();
	} else {
		glScissor(x, y, width, height);
	}
}

static void
my_glGetIntegerv(GLenum pname, GLint *data)
{
	if (divisor > 1 && pname == GL_VIEWPORT && app_viewport_set) {
		memcpy(data, app_viewport, sizeof(app_viewport));
		return;
	}
	if (divisor > 1 && pname == GL_SCISSOR_BOX && app_scissor_set) {
		memcpy(data, app_scissor, sizeof(app_scissor));
		return;
	}
	glGetIntegerv(pname, data);
}

static void
my_glBindFramebuffer(GLenum target, GLuint framebuffer)
{
	static unsigned said;

	glGetError();
	glBindFramebuffer(target, framebuffer);
	if (said++ < 12) {
		say(1, "gl glBindFramebuffer(0x%x, %u): error 0x%x\n", target, framebuffer, glGetError());
	}
	if (divisor > 1 && target != GL_READ_FRAMEBUFFER) {
		apply_view();
	}
}

static void
my_glFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer)
{
	struct context *c = current;

	if (attachment == GL_COLOR_ATTACHMENT0) {
		GLint fb = 0;

		glGetIntegerv(target == GL_READ_FRAMEBUFFER ? GL_READ_FRAMEBUFFER_BINDING : GL_FRAMEBUFFER_BINDING, &fb);
		if (fb != 0) {
			attachment_note((GLuint)fb, renderbuffer);
		}
	}
	if (c != NULL && renderbuffer != 0 && attachment == GL_COLOR_ATTACHMENT0) {
		for (unsigned i = 0; i < 4; i++) {
			struct drawable *d = &c->drawables[i];

			if (d->zero && d->renderbuffer == renderbuffer) {
				GLint bound = 0;

				glGetIntegerv(target == GL_READ_FRAMEBUFFER ? GL_READ_FRAMEBUFFER_BINDING : GL_FRAMEBUFFER_BINDING, &bound);
				if (bound != 0 && (GLuint)bound != d->framebuffer) {
					glFramebufferTexture2D(target, attachment, APPGL_TEXTURE_2D, d->textures[d->next], 0);
					d->attached = (GLuint)bound;
					say(1, "zero copy: framebuffer %d draws into the screen surface\n", bound);
					return;
				}
			}
		}
	}
	glFramebufferRenderbuffer(target, attachment, renderbuffertarget, renderbuffer);
}

static void
my_nothing(void)
{
	static int said;

	if (!said) {
		said = 1;
		say(1, "a gl function Mesa does not have was called (it did nothing); see the lines \"not bound\"\n");
	}
}

static void *
replacement(const char *name)
{
	void *f;

	if (strcmp(name, "glResolveMultisampleFramebufferAPPLE") == 0) {
		return (void *)my_glResolveMultisampleFramebufferAPPLE;
	}
	if (strcmp(name, "glRenderbufferStorageMultisampleAPPLE") == 0) {
		return (void *)my_glRenderbufferStorageMultisampleAPPLE;
	}
	if (strcmp(name, "glCompileShader") == 0) {
		return (void *)my_glCompileShader;
	}
	if (strcmp(name, "glShaderSource") == 0) {
		return (void *)my_glShaderSource;
	}
	if (strcmp(name, "glLinkProgram") == 0) {
		return (void *)my_glLinkProgram;
	}
	if (strcmp(name, "glTexImage2D") == 0) {
		return (void *)my_glTexImage2D;
	}
	if (strcmp(name, "glCompressedTexImage2D") == 0) {
		return (void *)my_glCompressedTexImage2D;
	}
	if (strcmp(name, "glCheckFramebufferStatus") == 0) {
		return (void *)my_glCheckFramebufferStatus;
	}
	if (strcmp(name, "glDrawElements") == 0) {
		return (void *)my_glDrawElements;
	}
	if (strcmp(name, "glDrawArrays") == 0) {
		return (void *)my_glDrawArrays;
	}
	if (strcmp(name, "glFramebufferRenderbuffer") == 0) {
		return (void *)my_glFramebufferRenderbuffer;
	}
	if (strcmp(name, "glBindFramebuffer") == 0) {
		return (void *)my_glBindFramebuffer;
	}
	if (strcmp(name, "glViewport") == 0) {
		return (void *)my_glViewport;
	}
	if (strcmp(name, "glScissor") == 0) {
		return (void *)my_glScissor;
	}
	if (strcmp(name, "glGetIntegerv") == 0) {
		return (void *)my_glGetIntegerv;
	}
	if (strcmp(name, "glMapBufferOES") == 0) {
		return (void *)my_glMapBufferOES;
	}
	if (strcmp(name, "glUnmapBufferOES") == 0) {
		return (void *)my_glUnmapBufferOES;
	}
	if (strcmp(name, "glBindVertexArrayOES") == 0 || strcmp(name, "glGenVertexArraysOES") == 0 ||
	    strcmp(name, "glDeleteVertexArraysOES") == 0 || strcmp(name, "glIsVertexArrayOES") == 0) {
		char core[64];

		snprintf(core, sizeof(core), "%.*s", (int)(strlen(name) - 3), name);
		return (void *)OSMesaGetProcAddress(core);
	}
	if (strcmp(name, "glDiscardFramebufferEXT") == 0) {
		return (void *)my_glDiscardFramebufferEXT;
	}
	if ((f = (void *)OSMesaGetProcAddress(name)) != NULL) {
		return f;
	}
	return NULL;
}

/* ---- binding an image's gl* imports to Mesa (what fishhook does) ---------------------------------------- */

static unsigned bound, unbound;

static void
rebind_section(const struct section_64 *section, intptr_t slide, const struct nlist_64 *symbols,
    const char *strings, const uint32_t *indirect)
{
	const uint32_t *indices = indirect + section->reserved1;
	void **pointers = (void **)(slide + section->addr);
	size_t count = section->size / sizeof(void *);
	uintptr_t page = (uintptr_t)pointers & ~(uintptr_t)(vm_page_size - 1);
	size_t span = ((uintptr_t)(pointers + count) - page + vm_page_size - 1) & ~(uintptr_t)(vm_page_size - 1);
	int opened = 0;

	for (size_t i = 0; i < count; i++) {
		uint32_t index = indices[i];
		const char *name;
		void *to;

		if (index == INDIRECT_SYMBOL_ABS || index == INDIRECT_SYMBOL_LOCAL ||
		    index == (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS)) {
			continue;
		}
		name = strings + symbols[index].n_un.n_strx;
		if (name[0] != '_' || name[1] != 'g' || name[2] != 'l' || name[3] < 'A' || name[3] > 'Z') {
			continue;
		}
		if ((to = replacement(name + 1)) == NULL) {
			to = (void *)my_nothing;
			if (unbound++ < 40) {
				say(0, "not bound: %s\n", name + 1);
			}
		} else {
			bound++;
		}
		if (!opened) {
			vm_protect(mach_task_self(), page, span, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
			opened = 1;
		}
		pointers[i] = to;
	}
}

static void
rebind_image(const struct mach_header *header, intptr_t slide)
{
	const struct mach_header_64 *h = (const struct mach_header_64 *)header;
	const struct load_command *command;
	const struct segment_command_64 *linkedit = NULL;
	const struct symtab_command *symtab = NULL;
	const struct dysymtab_command *dysymtab = NULL;
	Dl_info info;
	uintptr_t base;

	if (off || h->magic != MH_MAGIC_64 || (h->flags & 0x80000000) != 0) {
		return;                         /* (MH_DYLIB_IN_CACHE: the system's own) */
	}
	if (dladdr(header, &info) == 0 || info.dli_fname == NULL ||
	    strncmp(info.dli_fname, "/System/", 8) == 0 || strncmp(info.dli_fname, "/usr/", 5) == 0 ||
	    strncmp(info.dli_fname, "/redwood/", 9) == 0) {
		return;
	}
	command = (const struct load_command *)(h + 1);
	for (uint32_t i = 0; i < h->ncmds; i++) {
		if (command->cmd == LC_SEGMENT_64 && strcmp(((const struct segment_command_64 *)command)->segname, "__LINKEDIT") == 0) {
			linkedit = (const struct segment_command_64 *)command;
		} else if (command->cmd == LC_SYMTAB) {
			symtab = (const struct symtab_command *)command;
		} else if (command->cmd == LC_DYSYMTAB) {
			dysymtab = (const struct dysymtab_command *)command;
		}
		command = (const struct load_command *)((const char *)command + command->cmdsize);
	}
	if (linkedit == NULL || symtab == NULL || dysymtab == NULL || dysymtab->nindirectsyms == 0) {
		return;
	}
	base = (uintptr_t)slide + linkedit->vmaddr - linkedit->fileoff;
	command = (const struct load_command *)(h + 1);
	for (uint32_t i = 0; i < h->ncmds; i++) {
		if (command->cmd == LC_SEGMENT_64) {
			const struct segment_command_64 *segment = (const struct segment_command_64 *)command;
			const struct section_64 *section = (const struct section_64 *)(segment + 1);

			if (strncmp(segment->segname, "__DATA", 6) == 0 || strncmp(segment->segname, "__AUTH", 6) == 0) {
				for (uint32_t s = 0; s < segment->nsects; s++) {
					uint32_t type = section[s].flags & SECTION_TYPE;

					if (type == S_LAZY_SYMBOL_POINTERS || type == S_NON_LAZY_SYMBOL_POINTERS) {
						rebind_section(&section[s], slide, (const struct nlist_64 *)(base + symtab->symoff),
						    (const char *)(base + symtab->stroff), (const uint32_t *)(base + dysymtab->indirectsymoff));
					}
				}
			}
		}
		command = (const struct load_command *)((const char *)command + command->cmdsize);
	}
	say(1, "%s: %u gl functions bound to Mesa, %u to nothing\n", strrchr(info.dli_fname, '/') + 1, bound, unbound);
	bound = unbound = 0;
}

/* ---- in -------------------------------------------------------------------------------------------------- */

static void
replace(Class class, const char *name, IMP ours, int class_method)
{
	SEL selector = sel_registerName(name);
	Method method = class_method ? class_getClassMethod(class, selector) : class_getInstanceMethod(class, selector);
	Class where = class_method ? object_getClass((id)class) : class;

	if (method == NULL) {
		class_addMethod(where, selector, ours, class_method ? "c24@0:8@16" : "v16@0:8");
		say(0, "EAGLContext had no %c%s: added\n", class_method ? '+' : '-', name);
		return;
	}
	if (!class_method && method == class_getInstanceMethod(class_getSuperclass(class), selector)) {
		class_addMethod(where, selector, ours, method_getTypeEncoding(method));
	} else {
		method_setImplementation(method, ours);
	}
}

__attribute__((constructor)) static void
install(void)
{
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	Class class;

	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0 && strstr(arguments, "appgl=0") != NULL) {
		off = 1;
		say(1, "appgl=0: nothing done\n");
		return;
	}
	{
		const char *a = strstr(arguments, "appgl_div=");

		if (a != NULL && atoi(a + 10) >= 1 && atoi(a + 10) <= 4) {
			divisor = atoi(a + 10);
		}
	}
	if (strstr(arguments, "appgl_copy=1") != NULL) {
		copy_only = 1;
	}
	if ((class = objc_getClass("EAGLContext")) == Nil) {
		dlopen("/System/Library/Frameworks/OpenGLES.framework/OpenGLES", RTLD_NOW);
		class = objc_getClass("EAGLContext");
	}
	if (class == Nil) {
		say(1, "no EAGLContext in this program: nothing to do\n");
		return;
	}
	replace(class, "initWithAPI:", (IMP)my_initWithAPI, 0);
	replace(class, "initWithAPI:sharegroup:", (IMP)my_initWithAPI_sharegroup, 0);
	replace(class, "initWithAPI:properties:", (IMP)my_initWithAPI_properties, 0);
	replace(class, "API", (IMP)my_API, 0);
	replace(class, "sharegroup", (IMP)my_sharegroup, 0);
	replace(class, "isMultiThreaded", (IMP)my_multiThreaded, 0);
	replace(class, "setMultiThreaded:", (IMP)my_setMultiThreaded, 0);
	replace(class, "renderbufferStorage:fromDrawable:", (IMP)my_renderbufferStorage, 0);
	replace(class, "presentRenderbuffer:", (IMP)my_presentRenderbuffer, 0);
	replace(class, "dealloc", (IMP)my_dealloc, 0);
	replace(class, "setCurrentContext:", (IMP)my_setCurrentContext, 1);
	replace(class, "currentContext", (IMP)my_currentContext, 1);
	/* every image there is now, and every one loaded later, is called with this */
	_dyld_register_func_for_add_image(rebind_image);
	say(1, "EAGLContext is ours: OpenGL ES by Mesa\n");
}
