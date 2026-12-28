// SPDX-License-Identifier: MIT
/* See rtc_boot.hpp. The registration follows rtc_bcm2712.cpp. */

#include "rtc_boot.hpp"
#include "malum_platform.hpp"
#include "rtc_rk3588.hpp"
#include "vma2_kpi.hpp"

namespace malum::rtc {

namespace {

inline constexpr uint32_t kInstanceSize = 0x200u;

CustomMetaClass g_meta{};
uint64_t *g_vptr = nullptr;
IOService *g_svc = nullptr;
IOLock *g_lock = nullptr;     /* for changes of the next four */
int64_t g_offset_us = 0;      /* calendar time minus uptime. Atomic: the kernel reads it without the lock. */
bool g_counter_dated = false; /* the calendar minus the counter means something */
bool g_store_wanted = false, g_storing = false;
JumpGuard g_jump_guard{};
Counter g_counter{}; /* fixed before anyone can ask for it */

int64_t uptime_us() noexcept {
    return static_cast<int64_t>(now_usec());
}

uint64_t calendar_us() noexcept {
    const int64_t t = __atomic_load_n(&g_offset_us, __ATOMIC_RELAXED) + uptime_us();
    return t > 0 ? static_cast<uint64_t>(t) : 0u;
}

/* The chip gets the calendar, and has to begin its seconds together with the counter's: `timed` measures its time from the
 * network against the counter and refuses it for a while if the counter is off by more than about 0.1 s after a restart.
 * How long after the setting the chip's first second ends isn't documented for the HYM8563, so that is measured.
 * Any user can ask for this again and again, and each time stops the chip. So the same time isn't stored twice within a
 * minute, in which the chip can't drift far. */
void store_time() noexcept {
    static uint32_t lead_us = 1000000u;
    static int64_t stored_offset_us = 0;
    static uint64_t stored_at_us = 0u;
    constexpr int64_t kCloseUs = 20000;
    constexpr uint64_t kAgainUs = 60000000u;
    for (uint32_t tries = 0; tries < 3u; ++tries) {
        const int64_t offset_us = __atomic_load_n(&g_offset_us, __ATOMIC_RELAXED);
        const int64_t moved_us = offset_us - stored_offset_us;
        if (stored_at_us && now_usec() - stored_at_us < kAgainUs && moved_us < kCloseUs &&
            moved_us > -kCloseUs)
            return;
        kpi_IOSleep(g_counter.wait_us(now_usec(), lead_us) / 1000u);
        const uint64_t second =
            (g_counter.at(now_usec()) + lead_us + 500000u) / 1000000u; /* the one to meet */
        const int64_t utc_us = static_cast<int64_t>(second * 1000000u) - g_counter.ahead_us + offset_us;
        if (utc_us < 1000000 || utc_us > 0xFFFFFFFFll * 1000000) return;
        const auto epoch = static_cast<uint32_t>((utc_us + 500000) / 1000000);
        if (!g_jump_guard.may_store(epoch, now_usec())) return;
        stored_at_us = 0u;
        if (!store_chip(epoch - 1u, second < epoch ? epoch - static_cast<uint32_t>(second) : 0u)) return;
        if (!wait_for_chip_second()) {
            klog("[MALUM-RTC] the clock chip is set to %u but does not run\n", epoch);
            return;
        }
        const int64_t late_us = static_cast<int64_t>(g_counter.at(now_usec()) - second * 1000000u);
        lead_us = static_cast<uint32_t>(static_cast<int64_t>(lead_us) + late_us);
        if (late_us < kCloseUs && late_us > -kCloseUs) {
            klog("[MALUM-RTC] the clock chip is set to %u, %lld us from the counter\n", epoch, late_us);
            stored_offset_us = offset_us;
            stored_at_us = now_usec();
            kpi_IORegistryEntry_setPropU64(g_svc, "RTCEpochSeconds", epoch, 64u); /* what the chip got last */
            return;
        }
    }
    klog("[MALUM-RTC] the clock chip's seconds do not meet the counter's\n");
}

void store_thread(void *) noexcept {
    for (;; store_time()) {
        const platform::ScopedIoLock lock(g_lock);
        g_storing = g_store_wanted;
        g_store_wanted = false;
        if (!g_storing) break;
    }
    kpi_IOExitThread();
}

/* macOS has set or corrected its calendar. It is read here, under the lock, so that the later of two calls has the newer
 * time. The chip gets it on a thread, since that takes a few seconds. */
void calendar_changed() noexcept {
    const platform::ScopedIoLock lock(g_lock);
    unsigned long secs = 0u;
    uint32_t microsecs = 0u;
    kpi_clock_get_calendar_microtime(&secs, &microsecs);
    const int64_t uptime = uptime_us();
    if (secs > 0xFFFFFFFFull) return;
    __atomic_store_n(&g_offset_us, static_cast<int64_t>(secs * 1000000ull + microsecs) - uptime,
                     __ATOMIC_RELAXED);
    g_counter_dated = true;
    if (!g_svc) return;
    g_store_wanted = true;
    if (g_storing) return;
    g_storing = true;
    if (kpi_IOCreateThread(store_thread, nullptr)) return;
    g_storing = false;
    klog("[MALUM-RTC] no thread to set the clock chip, it stays as it is until the next correction\n");
}

const OSMetaClass *get_meta_class(const void *) noexcept {
    return g_meta.as_meta();
}
OSObject *alloc_null(const OSMetaClass *) noexcept {
    return nullptr;
}
void dtor_noop(void *) noexcept {}
void destroy(void *obj) noexcept {
    kpi_IOFreeData(obj, kInstanceSize);
}
long get_gmt(void *) noexcept {
    return static_cast<long>(calendar_us() / 1000000u);
}
/* XNU calls the two setters after it has set its own calendar. */
void set_gmt(void *, long) noexcept {
    calendar_changed();
}
/* The interface's names say microseconds, but macOS 27 means nanoseconds: clock_initialize_calendar() divides by 1000. */
void get_utc(void *, unsigned long *secs, unsigned int *nanosecs) noexcept {
    const uint64_t t = calendar_us();
    if (secs) *secs = static_cast<unsigned long>(t / 1000000u);
    if (nanosecs) *nanosecs = static_cast<unsigned int>(t % 1000000u * 1000u);
}
void set_utc(void *, unsigned long, unsigned int) noexcept {
    calendar_changed();
}
void set_alarm_enable(void *, uint32_t) noexcept {}
uint64_t get_counter(void *) noexcept {
    return g_counter.at(now_usec());
}

/* kern.monotoniclock_offset_usecs: UTC minus the counter. `timed` takes 0 as "the counter began anew" and then doesn't trust
 * what it saved. It writes the offset after every correction, also after a slow one, of which IORTC isn't told. Any
 * user may write it, so the value isn't used: the calendar itself, which only root sets, goes to the chip. */
int offset_sysctl(void *oid, void *, int, SysctlReq *req) noexcept {
    int64_t offset = 0;
    {
        const platform::ScopedIoLock lock(g_lock);
        if (g_counter_dated) offset = g_offset_us - g_counter.ahead_us;
    }
    const int error = kpi_sysctl_handle_quad(oid, &offset, 0, req);
    if (!error && req->new_user) calendar_changed();
    return error;
}

/* The PL031 has registered the counter's sysctls. Their handlers ask the object in arg1 through a slot past IORTC's. */
void serve_counter(IOService *svc) noexcept {
    kpi_pl031_monotonicclock.arg1 = svc;
    kpi_pl031_monotonicclock_usecs.arg1 = svc;
    kpi_avp_monotoniclock_offset_usecs.handler = reinterpret_cast<void *>(offset_sysctl);
    kpi_sysctl_register_oid(&kpi_avp_monotoniclock_offset_usecs);
}

/* The packer's PL031, a page of RAM: the kernel waits for some IORTC before this driver can start, and would go on asking
 * that one. Kept after its end: its sysctls point to it until serve_counter(). */
bool retire_virtual_clock() noexcept {
    constexpr IOOptionBits kTerminateRequired = 1u; /* kIOServiceRequired */
    OSDictionary *match = kpi_IOService_serviceMatching("IORTC", nullptr);
    if (!match) return false;
    IOService *old = kpi_IOService_copyMatchingService(match);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(match));
    if (!old || kpi_IOService_terminate(old, kTerminateRequired)) return true;
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(old));
    return false;
}

} // namespace

bool start_clock() noexcept {
    if (g_svc) return true;
    IOService *resources = kpi_IOService_getResourceService();
    if (!g_lock) g_lock = kpi_IOLockAlloc();
    if (!resources || !g_lock) return false;
    uint64_t arg = 0u;
    (void)kpi_PE_parse_boot_argn("malum_epoch", &arg, sizeof(arg));
    ChipTime chip = read_chip();
    const StartTime start = choose_start(chip.epoch, arg);
    if (start.from == StartTime::From::Chip) {
        g_jump_guard.start(chip.epoch, chip.at_us);
    } else {
        if (chip.epoch) klog("[MALUM-RTC] the clock chip's %u is not taken\n", chip.epoch);
        chip = {0u, 0u, now_usec()};
    }
    {
        void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
        const bool ok = g_meta.init("MalumBootRTC", &kpi_gMetaClass_IORTC, kInstanceSize, alloc_null);
        if (mod) kpi_OSMetaClass_postModLoad(mod);
        if (!ok) return false;
    }
    static_assert(kpi::kSlotRtcGetMonotonicTimeUsec >= kpi::kVtableSlotsIORTC);
    g_vptr = clone_vtable(kpi_vtable_IORTC, kpi::kVtableSlotsIORTC,
                          kpi::kSlotRtcGetMonotonicTimeUsec + 1u - kpi::kVtableSlotsIORTC);
    if (!g_vptr) return false;
    void *obj = kpi_IOMallocData(kInstanceSize);
    if (!obj) return false;
    set_vslot(g_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_vptr, kpi::kSlotDtorD0, destroy);
    set_vslot(g_vptr, kpi::kSlotGetMetaClass, get_meta_class);
    set_vslot(g_vptr, kpi::kSlotRtcGetGMTTimeOfDay, get_gmt);
    set_vslot(g_vptr, kpi::kSlotRtcSetGMTTimeOfDay, set_gmt);
    set_vslot(g_vptr, kpi::kSlotRtcGetUTCTimeOfDay, get_utc);
    set_vslot(g_vptr, kpi::kSlotRtcSetUTCTimeOfDay, set_utc);
    set_vslot(g_vptr, kpi::kSlotRtcSetAlarmEnable, set_alarm_enable);
    set_vslot(g_vptr, kpi::kSlotRtcGetMonotonicTimeUsec, get_counter);

    mem_zero(obj, kInstanceSize);
    auto *svc = static_cast<IOService *>(obj);
    kpi_IORTC_ctor(svc, g_meta.as_meta());
    install_vptr(svc, g_vptr);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!kpi_IOService_init(svc, nullptr) || !kpi_IOService_attach(svc, resources)) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(svc));
        return false;
    }
    kpi_IORegistryEntry_setName(svc, "MalumBootRTC", nullptr);
    kpi_IORegistryEntry_setPropU64(svc, "RTCFromChip", start.from == StartTime::From::Chip, 32u);

    /* A date from the boot-args is older than now, so the clock is then behind and never ahead. */
    g_offset_us = static_cast<int64_t>(start.epoch * 1000000ull) - static_cast<int64_t>(chip.at_us);
    g_counter.start(chip.epoch, chip.began, chip.at_us);
    g_counter_dated = chip.began != 0u;
    if (!kpi_IOService_start(svc, resources) || !retire_virtual_clock()) {
        kpi_IOService_detach(svc, resources);
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(svc));
        klog("[MALUM-RTC] cannot replace the virtual clock\n");
        return false;
    }
    kpi_IOService_registerService(svc, 0u);
    kpi_IOService_publishResource("IORTC", reinterpret_cast<OSObject *>(svc));
    g_svc = svc;
    serve_counter(svc);
    kpi_clock_initialize_calendar();
    klog("[MALUM-RTC] clock starts at %u, from %s\n", start.epoch,
         start.from == StartTime::From::Chip ? "the clock chip"
         : start.from == StartTime::From::BootArg
             ? "the boot-arg malum_epoch"
             : "nowhere: WRONG until macOS gets the time from the network");
    if (chip.began)
        klog("[MALUM-RTC] the monotonic counter goes on at %llu s\n", g_counter.at(now_usec()) / 1000000u);
    else
        klog("[MALUM-RTC] the monotonic counter begins anew: macOS will not trust the time it saved\n");
    return true;
}

} // namespace malum::rtc
