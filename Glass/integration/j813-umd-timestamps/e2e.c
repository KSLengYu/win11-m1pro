/* SPDX-License-Identifier: MIT */
/* GET_TIME case (R27). argv[1] = scenario:
 *   s0-1ghz   the kernel after its S0 fix, counter at 1 GHz: the escape answers the counter in nanoseconds;
 *   24mhz     today's kernel on a 24 MHz counter: ticks x 125 / 3 nanoseconds (ntasi_agx_t6020_ticks_to_ns);
 *   fail-1ghz today's kernel on the J813's 1 GHz counter: STATUS_DEVICE_CONFIGURATION_ERROR (Escape.c:268-272).
 * The device declares command_timestamp_frequency_hz = 1e9 (core/agxw_agx3_params.c:22, :121), as the KMD does.
 * Prints what each consumer returns; checks the exact values. */
static int scenario;
static const uint64_t ticks_1ghz = UINT64_C(123456789012);   /* ~123 s of a 1 GHz counter */
static const uint64_t ticks_24mhz = UINT64_C(2962962963);     /* ~123 s of a 24 MHz counter */
static unsigned escapes;

static agx_kmt_status escape_effect(struct agx_kmt_escape *e)
{
    struct agxw_escape_header *h = e->pPrivateDriverData;
    struct drm_asahi_get_time *t = (void *)((char *)e->pPrivateDriverData + sizeof(*h));

    escapes++;
    assert(e->PrivateDriverDataSize == sizeof(*h) + AGXW_GET_TIME_SIZE);
    assert(h->magic == AGXW_ESCAPE_MAGIC && h->version == AGXW_ESCAPE_VERSION && h->op == AGXW_ESC_GET_TIME &&
           h->payload_size == AGXW_GET_TIME_SIZE && t->flags == 0);
    switch (scenario) {
    case 0: t->gpu_timestamp = ticks_1ghz; return 0;
    case 1: t->gpu_timestamp = ticks_24mhz * 125u / 3u; return 0;
    default: h->status = -EIO; return (agx_kmt_status)0xC0000182; /* STATUS_DEVICE_CONFIGURATION_ERROR */
    }
}

/* The winsys dispatcher's GET_TIME case (agx_device_d3dkmt.c: "case DRM_IOCTL_ASAHI_GET_TIME: return
 * d3dkmt_get_time(dev, req);"). */
static int simple_ioctl(struct agx_device *dev, unsigned req, void *arg)
{
    if (req == DRM_IOCTL_ASAHI_GET_TIME)
        return d3dkmt_get_time(dev, arg);
    errno = EINVAL;
    return -1;
}

int main(int argc, char **argv)
{
    static const char *const names[] = {"s0-1ghz", "24mhz", "fail-1ghz"};
    struct agx_d3dkmt_winsys ws = {.adapter = 0x40000040u, .fns = {escape_effect}};
    struct hk_device hk = {.dev = {.ops = {simple_ioctl}, .ws = &ws,
                                   .params = {.command_timestamp_frequency_hz = NSEC_PER_SEC}}};
    struct pipe_screen screen = {.dev = &hk.dev};
    uint64_t vulkan = UINT64_MAX, query_raw, query_ns, screen_ts;
    VkResult vr;
    uint64_t want;

    for (scenario = 0; scenario < 3 && (argc < 2 || strcmp(argv[1], names[scenario])); scenario++)
        ;
    if (scenario == 3)
        return 2;
    agx_init_timestamps(&hk.dev);
    vr = hk_get_timestamp(&hk.vk, &vulkan);              /* Vulkan DEVICE time domain (hk_device.c:584-589) */
    query_raw = agx_get_gpu_timestamp(&hk.dev);         /* Gallium PIPE_QUERY_TIMESTAMP start (agx_query.c:365) */
    query_ns = agx_gpu_timestamp_to_ns(&hk.dev, query_raw); /* its result copy (agx_query.c:436) */
    screen_ts = agx_get_timestamp(&screen);             /* Gallium screen get_timestamp (agx_pipe.c:2825-2828) */
    want = scenario == 0 ? ticks_1ghz : scenario == 1 ? ticks_24mhz * 125u / 3u : 0u;
    printf("RESULT scenario=%s escapes=%u user_ts_to_ns=%llu/%llu vk_result=%d vulkan_device_ts=%llu"
           " gallium_query_raw=%llu gallium_query_ns=%llu gallium_screen_ts=%llu expected=%llu\n",
           names[scenario], escapes, (unsigned long long)hk.dev.user_timestamp_to_ns.num,
           (unsigned long long)hk.dev.user_timestamp_to_ns.den, vr, (unsigned long long)vulkan,
           (unsigned long long)query_raw, (unsigned long long)query_ns, (unsigned long long)screen_ts,
           (unsigned long long)want);
    if (escapes != 3 || vr != VK_SUCCESS || vulkan != want || query_raw != want || query_ns != want || screen_ts != want ||
        hk.dev.user_timestamp_to_ns.num != hk.dev.user_timestamp_to_ns.den) {
        printf("FAIL scenario %s\n", names[scenario]);
        return 1;
    }
    printf("PASS scenario %s\n", names[scenario]);
    return 0;
}
