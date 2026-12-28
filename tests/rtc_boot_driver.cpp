// SPDX-License-Identifier: MIT
/* Exercise RTC registration with a live PL031 and failing IOKit calls. */
#include "rtc_boot.hpp"
#include "rtc_rk3588.hpp"
#include "vma2_kpi.hpp"
#include <cstdlib>
#include <string_view>

using namespace malum;
struct malum::OSMetaClass {
    uint64_t vtable;
};
namespace {
std::string_view fault;
int old, resources, dictionary;
bool attached, started, retired, registered, published, calendar, destroyed, offset_registered;
int old_refs;
int64_t seen_offset = -1;
unsigned long calendar_secs;
void check(bool ok) {
    if (!ok) std::abort();
}
} // namespace

/* A chip whose first second is over 0.506 s after it was set, which the driver has to find out */
uint64_t uptime_us = 1;
struct {
    uint32_t epoch, began;
    uint64_t next_us;
} chip;
rtc::ChipTime rtc::read_chip() noexcept {
    return {};
}
bool rtc::store_chip(uint32_t epoch, uint32_t began) noexcept {
    chip = {epoch, began, uptime_us + 506000};
    uptime_us += 5000;
    return true;
}
bool rtc::wait_for_chip_second() noexcept {
    uptime_us = chip.next_us;
    ++chip.epoch;
    return true;
}

extern "C" {
void kpi_IOSleep(unsigned ms) {
    uptime_us += ms * 1000 + 700;
}
void *kpi_IOCreateThread(IOThreadFunc run, void *arg) {
    run(arg);
    return &resources;
}
void kpi_IOExitThread() {}
IOLock *kpi_IOLockAlloc() {
    return reinterpret_cast<IOLock *>(&resources);
}
void kpi_IOLockLock(IOLock *) {}
void kpi_IOLockUnlock(IOLock *) {}
const OSMetaClass kpi_gMetaClass_IORTC{1};
const uint64_t kpi_vtable_OSMetaClass[320]{}, kpi_vtable_IORTC[2 + kpi::kVtableSlotsIORTC]{};
void *kpi_OSMetaClass_preModLoad(const char *) {
    return &resources;
}
int kpi_OSMetaClass_postModLoad(void *) {
    return 0;
}
void kpi_OSMetaClass_ctor(OSMetaClass *, const char *, const OSMetaClass *, unsigned) {}
void kpi_OSMetaClass_instanceConstructed(const OSMetaClass *) {}
void *kpi_IOMallocData(size_t n) {
    return std::malloc(n);
}
void kpi_IOFreeData(void *p, size_t) {
    std::free(p);
}
void kpi_clock_get_uptime(uint64_t *out) {
    *out = uptime_us * 1000;
}
void kpi_absolutetime_to_nanoseconds(uint64_t t, uint64_t *out) {
    *out = t;
}
int kpi_PE_parse_boot_argn(const char *, void *, int) {
    return 0;
}
void malum_darwin_iolog_tramp(const char *, const uint64_t *, size_t) {}
IOService *kpi_IOService_getResourceService() {
    return reinterpret_cast<IOService *>(&resources);
}
void kpi_IORTC_ctor(IOService *, const OSMetaClass *) {}
void kpi_IORegistryEntry_setName(void *, const char *, const IORegistryPlane *) {}
bool kpi_IORegistryEntry_setPropU64(void *, const char *, uint64_t, unsigned) {
    return true;
}
bool kpi_IOService_init(IOService *, OSDictionary *) {
    return fault != "init";
}
bool kpi_IOService_attach(IOService *, IOService *) {
    return attached = fault != "attach";
}
void kpi_IOService_detach(IOService *, IOService *) {
    check(attached);
    attached = false;
}
bool kpi_IOService_start(IOService *, IOService *) {
    check(attached);
    return started = fault != "start";
}
OSDictionary *kpi_IOService_serviceMatching(const char *, OSDictionary *) {
    return fault == "match" ? nullptr : reinterpret_cast<OSDictionary *>(&dictionary);
}
IOService *kpi_IOService_copyMatchingService(OSDictionary *) {
    ++old_refs;
    return reinterpret_cast<IOService *>(&old);
}
bool kpi_IOService_terminate(IOService *svc, IOOptionBits) {
    check(started && static_cast<void *>(svc) == &old);
    return retired = fault != "terminate";
}
void kpi_OSObject_release(const OSObject *p) {
    const void *obj = p;
    if (obj == &dictionary) return;
    if (obj == &old) {
        --old_refs;
        return;
    }
    check(!attached && !destroyed);
    auto *table = *static_cast<const uint64_t *const *>(obj);
    reinterpret_cast<void (*)(void *)>(table[kpi::kSlotDtorD0])(const_cast<void *>(obj));
    destroyed = true;
}
void kpi_IOService_registerService(IOService *, IOOptionBits) {
    check(retired);
    registered = true;
}
void kpi_IOService_publishResource(const char *, OSObject *) {
    check(registered);
    published = true;
}
void kpi_clock_initialize_calendar() {
    check(published && offset_registered);
    calendar = true;
}
SysctlOid kpi_pl031_monotonicclock{}, kpi_pl031_monotonicclock_usecs{}, kpi_avp_monotoniclock_offset_usecs{};
void kpi_sysctl_register_oid(SysctlOid *oid) {
    check(retired && oid == &kpi_avp_monotoniclock_offset_usecs && oid->handler);
    offset_registered = true;
}
int kpi_sysctl_handle_quad(void *, void *value, int, SysctlReq *) {
    seen_offset = *static_cast<int64_t *>(value);
    return 0;
}
void kpi_clock_get_calendar_microtime(unsigned long *secs, uint32_t *us) {
    *secs = calendar_secs;
    *us = 250000;
}
}

int main(int argc, char **argv) {
    check(argc == 2);
    fault = argv[1];
    const bool ok = fault == "ok";
    check(rtc::start_clock() == ok);
    check(retired == ok && attached == ok && registered == ok && published == ok && calendar == ok);
    check(destroyed != ok && old_refs == int(ok));
    check(!!kpi_pl031_monotonicclock_usecs.arg1 == ok && !!kpi_pl031_monotonicclock.arg1 == ok);
    if (!ok) return 0;
    void *clock = kpi_pl031_monotonicclock_usecs.arg1;
    auto *table = *static_cast<uint64_t *const *>(clock);
    const auto counter = reinterpret_cast<uint64_t (*)(void *)>(table[kpi::kSlotRtcGetMonotonicTimeUsec]);
    const auto set =
        reinterpret_cast<void (*)(void *, unsigned long, unsigned)>(table[kpi::kSlotRtcSetUTCTimeOfDay]);
    const auto offset = reinterpret_cast<int (*)(void *, void *, int, SysctlReq *)>(
        kpi_avp_monotoniclock_offset_usecs.handler);
    SysctlReq req{};
    check(!offset(nullptr, nullptr, 0, &req) && seen_offset == 0); /* the chip had nothing */
    for (unsigned long secs : {1798500000ul, 1798492800ul}) {      /* the second is a correction backwards */
        const uint64_t before = counter(clock);
        calendar_secs = secs;
        set(clock, secs, 250000000);
        /* What the chip would give after a restart: the counter without a gap, and the time to half a second */
        const int64_t gap = (chip.epoch - chip.began) * 1000000ll - static_cast<int64_t>(counter(clock));
        check(counter(clock) > before && gap < 20000 && gap > -20000);
        check(chip.epoch - secs < 5 && !offset(nullptr, nullptr, 0, &req));
        const int64_t utc = seen_offset + static_cast<int64_t>(counter(clock));
        check(utc - chip.epoch * 1000000ll < 520000 && utc - chip.epoch * 1000000ll > -520000);
    }
}
