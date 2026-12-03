#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "hwy_smoke_tests.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>

#include "test_harness.h"

#include <cmath>
#include <cstddef>
#include <iostream>
#include <vector>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::test::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

void mulAddArray(const float* HWY_RESTRICT a, const float* HWY_RESTRICT b,
                 const float* HWY_RESTRICT c, float* HWY_RESTRICT out, size_t count) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        const auto va = hn::LoadU(d, a + i);
        const auto vb = hn::LoadU(d, b + i);
        const auto vc = hn::LoadU(d, c + i);
        hn::StoreU(hn::MulAdd(va, vb, vc), d, out + i);
    }
    for (; i < count; ++i) {
        out[i] = a[i] * b[i] + c[i];
    }
}

int64_t currentTargetId() {
    return HWY_TARGET;
}

} // namespace sony2fuji::test::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::test {
HWY_EXPORT(mulAddArray);
HWY_EXPORT(currentTargetId);

void runHighwaySmokeTest() {
    constexpr size_t kCount = 137;
    std::vector<float> a(kCount), b(kCount), c(kCount), out(kCount);
    for (size_t i = 0; i < kCount; ++i) {
        a[i] = 0.25f * static_cast<float>(i % 19) - 1.5f;
        b[i] = 0.125f * static_cast<float>((i * 7) % 23) + 0.5f;
        c[i] = -0.375f * static_cast<float>((i * 3) % 11);
    }

    HWY_DYNAMIC_DISPATCH(mulAddArray)(a.data(), b.data(), c.data(), out.data(), kCount);
    const int64_t target = HWY_DYNAMIC_DISPATCH(currentTargetId)();
    const char* targetName = hwy::TargetName(target);
    std::cout << "Highway active target: " << (targetName ? targetName : "unknown") << '\n';

    float maxErr = 0.0f;
    bool allFinite = true;
    for (size_t i = 0; i < kCount; ++i) {
        const float expected = a[i] * b[i] + c[i];
        allFinite = allFinite && std::isfinite(out[i]);
        maxErr = std::max(maxErr, std::fabs(out[i] - expected));
    }

    rawlab::test::checkPass(allFinite && maxErr <= 1e-5f,
                            "Highway dynamic dispatch MulAdd matches scalar reference");
    rawlab::test::checkPass(target != 0 && hwy::SupportedTargets() != 0,
                            "Highway dynamic dispatch selects a valid runtime target");
#if defined(__aarch64__) || defined(_M_ARM64)
    rawlab::test::checkPass((hwy::SupportedTargets() & (HWY_NEON | HWY_NEON_WITHOUT_AES)) != 0,
                            "ARM64 host supports Highway NEON target");
#endif
}
} // namespace sony2fuji::test

int main() {
    rawlab::test::resetFailures();
    sony2fuji::test::runHighwaySmokeTest();
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
#endif
