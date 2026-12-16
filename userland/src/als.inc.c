/*
 * ---- backboardd: light and proximity (A22 5G, STK3xxx) -------------------------------------------
 *
 * Boot-arg als=1 (with a22sens=7 in the kernel): kern.redwood.als, "lux proximity near count"
 * (bsd/dev/redwood_a22sensors.c), five times a second, becomes two HID services of ours, as an
 * iPhone has them: an ambient light sensor (Apple vendor page 0xff00, usage 4) for CoreBrightness's
 * auto-brightness, and a proximity sensor (usage 8). Included by inject.c (guias/hakios-a22/a22-als.py).
 */
extern IOHIDEventRef IOHIDEventCreateAmbientLightSensorEvent(CFAllocatorRef allocator, uint64_t time, int32_t level,
    int32_t channel0, int32_t channel1, int32_t channel2, int32_t channel3, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateProximtyEvent(CFAllocatorRef allocator, uint64_t time, uint32_t detection_mask,
    uint32_t options);              /* sic: the name IOKit exports */
extern void IOHIDEventSetFloatValue(IOHIDEventRef event, uint32_t field, double value);

#define HID_PAGE_APPLE_VENDOR           0xff00
#define HID_USAGE_AMBIENT_LIGHT         0x04
#define HID_USAGE_PROXIMITY             0x08
#define ALS_FIELD_ILLUMINANCE           ((12u << 16) | 11)      /* kIOHIDEventTypeAmbientLightSensor, Illuminance */
#define PROXIMITY_LARGE_BODY_CONTACT    0x20

static void *
als_thread(void *arg)
{
	IOHIDEventSystemClientRef client = arg;
	IOHIDServiceClientRef light, near_service;
	int last_lux = -1, last_near = -1, sent = 0;
	uint64_t last_sent = 0;
	mach_timebase_info_data_t tb;

	mach_timebase_info(&tb);
	light = make_service(client, "Redwood ambient light", HID_PAGE_APPLE_VENDOR, HID_USAGE_AMBIENT_LIGHT, false);
	near_service = make_service(client, "Redwood proximity", HID_PAGE_APPLE_VENDOR, HID_USAGE_PROXIMITY, false);
	say("redwood: als: light service %p, proximity %p\n", (void *)light, (void *)near_service);
	for (;;) {
		char value[64] = "";
		size_t length = sizeof(value) - 1;
		int lux, prox, near, count;
		uint64_t now = mach_absolute_time();

		usleep(200000);
		if (sysctlbyname("kern.redwood.als", value, &length, NULL, 0) != 0 ||
		    sscanf(value, "%d %d %d %d", &lux, &prox, &near, &count) != 4) {
			if (sent == 0 && (now - last_sent) * tb.numer / tb.denom > 10000000000ULL) {
				say("redwood: als: kern.redwood.als says \"%s\": waiting (a22sens=7?)\n", value);
				last_sent = now;
			}
			continue;
		}
		/* light: on a change of more than 5 % (or 3 lux), or every two seconds */
		int d = lux - last_lux;
		if (light != NULL && (last_lux < 0 || (d < 0 ? -d : d) * 20 > last_lux || (d < 0 ? -d : d) > 3 ||
		    (now - last_sent) * tb.numer / tb.denom > 2000000000ULL)) {
			IOHIDEventRef event = IOHIDEventCreateAmbientLightSensorEvent(NULL, now, lux, lux, lux, 0, 0, 0);
			if (event != NULL) {
				IOHIDEventSetFloatValue(event, ALS_FIELD_ILLUMINANCE, (double)lux);
				IOHIDEventSetIntegerValue(event, FIELD_IS_BUILT_IN, 1);
				IOHIDVirtualServiceClientDispatchEvent(light, event);
				CFRelease(event);
			}
			if (sent++ < 5 || sent % 300 == 0) {
				say("redwood: als: luz %d lux (proximidad %d, cerca %d) enviada #%d\n", lux, prox, near, sent);
			}
			last_lux = lux;
			last_sent = now;
		}
		if (near_service != NULL && near != last_near) {
			IOHIDEventRef event = IOHIDEventCreateProximtyEvent(NULL, now, near ? PROXIMITY_LARGE_BODY_CONTACT : 0, 0);
			if (event != NULL) {
				IOHIDEventSetIntegerValue(event, FIELD_IS_BUILT_IN, 1);
				IOHIDVirtualServiceClientDispatchEvent(near_service, event);
				CFRelease(event);
			}
			say("redwood: als: proximidad %s (%d)\n", near ? "CERCA" : "lejos", prox);
			last_near = near;
		}
	}
	return NULL;
}

static void
als_start(IOHIDEventSystemClientRef client)
{
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	pthread_t thread;

	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) != 0 || strstr(arguments, "als=1") == NULL) {
		return;
	}
	if (pthread_create(&thread, NULL, als_thread, client) == 0) {
		pthread_detach(thread);
	}
}
