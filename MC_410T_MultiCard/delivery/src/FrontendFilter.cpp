#include "FrontendFilter.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <stdexcept>
#include <utility>

namespace frontend_filter {
namespace {

constexpr double kPi = 3.14159265358979323846264338327950288;
constexpr double kTukeyMadScale = 4.685 * 1.4826;
constexpr int kFitIterations = 5;

struct SectionState {
    double z1 = 0.0;
    double z2 = 0.0;
};

SectionState steadyState(const Section& section, double input, bool highpass,
                         double rampSlope) noexcept {
    if (highpass) {
        return {-section.b0 * input, section.b2 * (input - rampSlope)};
    }

    const double numerator = section.b0 + section.b1 + section.b2;
    const double denominator = 1.0 + section.a1 + section.a2;
    // Near DC, the rounded denominator can cancel. The bilinear design
    // has unity DC gain even when that ratio cannot be evaluated.
    const double output = numerator > 0.0 && denominator > 0.0
        ? input * (numerator / denominator) : input;
    return {output - section.b0 * input, section.b2 * input - section.a2 * output};
}

// Direct II transposed biquad recursion, a0 = 1:
//   y[n] = b0*x[n] + z1
//   z1   = b1*x[n] - a1*y[n] + z2
//   z2   = b2*x[n] - a2*y[n]
template <bool Reverse, bool CenterRamp = false, typename Sample>
void filterSection(const Section& s, Sample* x, std::size_t n, SectionState initial,
                   double rampStep = 0.0) noexcept {
    double z1 = initial.z1;
    double z2 = initial.z2;
    for (std::size_t i = 0; i < n; ++i) {
        Sample& sample = x[Reverse ? n - 1 - i : i];
        const double in = sample;
        const double out = s.b0 * in + z1;
        z1 = s.b1 * in - s.a1 * out + z2;
        if constexpr (CenterRamp) z1 -= rampStep;
        z2 = s.b2 * in - s.a2 * out;
        sample = static_cast<Sample>(out);
    }
}

// Estimate startup decay once per coefficient design. Keep the guard bounded
// even if a pole rounds to the unit circle at an extreme cutoff.
std::size_t estimateTransientSamples(const Coefficients& coeff) noexcept {
    double radius = 0.0;
    for (const Section& s : coeff.sections) {
        const auto discriminant = std::sqrt(std::complex<double>(s.a1 * s.a1 - 4.0 * s.a2));
        radius = std::max({radius, std::abs((-s.a1 + discriminant) * 0.5),
                          std::abs((-s.a1 - discriminant) * 0.5)});
    }
    const auto minPadding = static_cast<std::size_t>(3 * coeff.order);
    if (radius == 0.0) return minPadding;
    if (!(radius < 1.0)) return kMaxGuardSamples;
    const double decay = std::ceil(std::log(kPoleRemainder) / std::log(radius));
    return static_cast<std::size_t>(std::clamp(
        decay, static_cast<double>(minPadding), static_cast<double>(kMaxGuardSamples)));
}

void filterBothDirections(const Coefficients& coeff, double* work, std::size_t n,
                          double rampSlope = 0.0) noexcept {
    for (const Section& section : coeff.sections) {
        const auto initial = steadyState(section, work[0], coeff.highpass, rampSlope);
        if (coeff.highpass && section.b2 == 0.0 && rampSlope != 0.0) {
            // A real-pole high-pass maps a ramp to C = b0*slope/(1+a1).
            // Store y-C, since the reverse high-pass removes C. In these
            // coordinates z1 starts at -b0*x[0], with a -b0*slope step.
            // This avoids both cancellation and division near a unit pole.
            filterSection<false, true>(section, work, n, initial, section.b0 * rampSlope);
        } else {
            filterSection<false>(section, work, n, initial);
        }
        rampSlope = 0.0;
    }
    for (const Section& section : coeff.sections) {
        filterSection<true>(section, work, n,
                            steadyState(section, work[n - 1], coeff.highpass, 0.0));
    }
}

template <typename Sample>
void fillEvenGuards(Sample* samples, std::size_t n, std::size_t guard) noexcept {
    for (std::size_t j = 1; j <= guard; ++j) {
        *(samples - j) = samples[j];
        samples[n - 1 + j] = samples[n - 1 - j];
    }
}

double median(double* values, std::size_t count) {
    double* const middle = values + count / 2;
    std::nth_element(values, middle, values + count);
    if (count % 2 == 1) return *middle;
    return 0.5 * (*std::max_element(values, middle) + *middle);
}

double copiedMedian(const double* values, std::size_t count, double* buffer) {
    std::copy_n(values, count, buffer);
    return median(buffer, count);
}

void calculateResiduals(const BoundaryLine& line, const double* values,
                        const double* times, std::size_t count, double* residuals) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
        residuals[i] = values[i] - (line.level + line.slope * times[i]);
    }
}

double residualMad(const double* residuals, std::size_t count, double* buffer) {
    const double center = copiedMedian(residuals, count, buffer);
    for (std::size_t i = 0; i < count; ++i) {
        buffer[i] = std::abs(residuals[i] - center);
    }
    return median(buffer, count);
}

// Fill missing runs in the working copy so a non-finite sample cannot spread
// through either SOS pass. Extend the nearest valid value at either end.
void fillMissingSamples(double* samples, std::size_t n) noexcept {
    std::size_t right = 0;
    while (right < n && !std::isfinite(samples[right])) ++right;
    const double initial = right < n ? samples[right] : 0.0;
    std::fill_n(samples, right, initial);

    while (right < n) {
        const std::size_t left = right++;
        while (right < n && !std::isfinite(samples[right])) ++right;
        if (right == n) {
            std::fill(samples + left + 1, samples + n, samples[left]);
            break;
        }
        for (std::size_t i = left + 1; i < right; ++i) {
            const double fraction = static_cast<double>(i - left) / static_cast<double>(right - left);
            samples[i] = (1.0 - fraction) * samples[left] + fraction * samples[right];
        }
    }
}

bool filterRecord(float* x, std::size_t n, const Coefficients* hp, const Coefficients* lp,
                  Scratch& scratch) {
    if (!x || n < 2 || (!hp && !lp)) return false;

    const std::size_t hpGuard = hp ? extensionLength(n, *hp) : 0;
    const std::size_t lpGuard = lp ? extensionLength(n, *lp) : 0;
    const std::size_t guard = std::max(hpGuard, lpGuard);
    scratch.work.resize(n + 2 * guard);
    double* const samples = scratch.work.data() + guard;
    bool hasMissing = false;
    for (std::size_t i = 0; i < n; ++i) {
        samples[i] = x[i];
        if (!std::isfinite(x[i])) hasMissing = true;
    }
    if (hasMissing) fillMissingSamples(samples, n);

    if (hp) {
        const auto fitWindow = static_cast<std::size_t>(std::clamp(
            std::round(kSampleRateHz / hp->cutoffHz),
            static_cast<double>(kMinFitWindow), static_cast<double>(kMaxFitWindow)));
        const std::size_t window = std::min(n, fitWindow);
        const auto left = fitBoundaryLine(x, window, false, scratch);
        const auto right = fitBoundaryLine(x + n - window, window, true, scratch);
        for (std::size_t j = 1; j <= hpGuard; ++j) {
            const double distance = static_cast<double>(j);
            *(samples - j) = left.level - left.slope * distance;
            samples[n - 1 + j] = right.level - right.slope * distance;
        }
        filterBothDirections(*hp, samples - hpGuard, n + 2 * hpGuard, left.slope);
    }
    if (lp) {
        // Reflect the cropped high-pass result (or the original record).
        // Only the low-pass guard participates in the low-pass SOS passes.
        fillEvenGuards(samples, n, lpGuard);
        filterBothDirections(*lp, samples - lpGuard, n + 2 * lpGuard);
    }
    std::copy_n(samples, n, x);
    return true;
}

void requireOrder(int order) {
    if (order < kMinOrder || order > kMaxOrder)
        throw std::invalid_argument("frontend filter order out of range 1..8");
}

void requireCutoff(double cutoffHz) {
    const double nyquist = kSampleRateHz / 2.0;
    if (!(cutoffHz > 0.0) || !(cutoffHz < nyquist))
        throw std::invalid_argument("frontend filter cutoff out of range (0, Nyquist)");
}

// 把增益归一化到参考频点（低通 DC z=1，高通 Nyquist z=-1）。系数产出时 a0 已为 1。
void normalizeSection(Section& s, bool highpass) {
    // 增益：H(z) = (b0 + b1 z^-1 + b2 z^-2) / (1 + a1 z^-1 + a2 z^-2)
    //   z =  1 -> b0 + b1 + b2 / 1 + a1 + a2
    //   z = -1 -> b0 - b1 + b2 / 1 - a1 + a2
    const double num = highpass ? (s.b0 - s.b1 + s.b2) : (s.b0 + s.b1 + s.b2);
    const double den = highpass ? (1.0 - s.a1 + s.a2) : (1.0 + s.a1 + s.a2);
    // The unscaled bilinear numerator already has unity reference gain
    // analytically. Preserve it if the rounded denominator loses that gain.
    if (!(num > 0.0) || !(den > 0.0)) return;
    const double gain = num / den;
    s.b0 /= gain;
    s.b1 /= gain;
    s.b2 /= gain;
}

// 模拟原型一对共轭极点 -> 一个二阶节（双线性变换后）。
//   分母 s^2 + alpha*s + beta，其中 alpha = -2*Re(p) > 0，beta = |p|^2 = Ω^2。
//   低通分子 beta（零点在无穷远）；高通分子 s^2（零点在 s = 0）。
Section designPairSection(double alpha, double beta, bool highpass) {
    const double K = 2.0 * kSampleRateHz;  // 双线性变换 s = K (z-1)/(z+1)
    const double K2 = K * K;

    // s = K(z-1)/(z+1) 代入并同乘 (z+1)^2：
    //   分母 -> c0 z^2 + c1 z + c2
    const double c0 = K2 + alpha * K + beta;
    const double c1 = -2.0 * K2 + 2.0 * beta;
    const double c2 = K2 - alpha * K + beta;
    if (c0 == 0.0)
        throw std::runtime_error("frontend filter bilinear transform is singular");

    Section s;
    if (highpass) {
        // 分子 s^2 -> K^2 (z-1)^2 = K^2 z^2 - 2 K^2 z + K^2
        s.b0 = K2 / c0;
        s.b1 = -2.0 * K2 / c0;
        s.b2 = K2 / c0;
    } else {
        // 分子 beta -> beta (z+1)^2 = beta z^2 + 2 beta z + beta
        s.b0 = beta / c0;
        s.b1 = 2.0 * beta / c0;
        s.b2 = beta / c0;
    }
    s.a1 = c1 / c0;
    s.a2 = c2 / c0;
    normalizeSection(s, highpass);
    return s;
}

// 奇数阶时的实极点 p = -Ω -> 一阶节（b2 = a2 = 0）。
//   低通分子 Ω；高通分子 s。
Section designRealPoleSection(double omega, bool highpass) {
    const double K = 2.0 * kSampleRateHz;
    const double c0 = K + omega;
    const double c1 = omega - K;
    if (c0 == 0.0)
        throw std::runtime_error("frontend filter bilinear transform is singular");

    Section s;
    if (highpass) {
        // 分子 s -> K(z-1) = K z - K
        s.b0 = K / c0;
        s.b1 = -K / c0;
        s.b2 = 0.0;
    } else {
        // 分子 Ω -> Ω(z+1) = Ω z + Ω
        s.b0 = omega / c0;
        s.b1 = omega / c0;
        s.b2 = 0.0;
    }
    s.a1 = c1 / c0;
    s.a2 = 0.0;
    normalizeSection(s, highpass);
    return s;
}

// 高低通共用的设计流程。highpass 决定零点位置（无穷远 vs s = 0）与增益归一化频点。
Coefficients designPath(bool highpass, int order, double cutoffHz) {
    requireOrder(order);
    requireCutoff(cutoffHz);

    // 步骤 1：预畸变模拟截止 Ω = 2 · fs · tan(π · fc / fs)。
    const double fs = kSampleRateHz;
    const double angle = kPi * cutoffHz / fs;
    const double omega = angle < std::numeric_limits<double>::epsilon()
        ? (2.0 * kPi) * cutoffHz : 2.0 * fs * std::tan(angle);
    if (!(omega > 0.0) || !std::isfinite(omega))
        throw std::runtime_error("frontend filter prewarp produced a non-finite cutoff");

    Coefficients out;
    out.order = order;
    out.highpass = highpass;
    out.cutoffHz = cutoffHz;

    // 步骤 2：N 阶模拟 Butterworth 原型极点 p_k = Ω · exp(j · π · (2k + N − 1)/(2N))。
    //  θ_{N+1-k} = 2π − θ_k，故 k 与 N+1-k 构成共轭对；N 为奇数时 k = (N+1)/2
    //  落在 θ = π，即实极点 p = −Ω。
    std::vector<std::complex<double>> poles(static_cast<std::size_t>(order));
    for (int k = 1; k <= order; ++k) {
        const double theta = kPi * (2.0 * k + order - 1.0) / (2.0 * order);
        poles[static_cast<std::size_t>(k - 1)] =
            omega * std::polar(1.0, theta);
    }

    // 步骤 5/6：共轭对 -> 二阶节；奇数阶再补一个一阶节。按节顺序级联。
    out.sections.reserve(static_cast<std::size_t>((order + 1) / 2));
    for (int k = 1; k <= order / 2; ++k) {
        const std::complex<double> p = poles[static_cast<std::size_t>(k - 1)];
        const double alpha = -2.0 * p.real();   // = 2Ω|cosθ| > 0
        const double beta = std::norm(p);       // = Ω^2
        out.sections.push_back(designPairSection(alpha, beta, highpass));
    }
    if (order % 2 == 1) {
        out.sections.push_back(designRealPoleSection(omega, highpass));
        // 一阶节固定放在级联末尾，b2 = a2 = 0（任务 3.3 步骤 5）。
    }
    out.transientSamples = estimateTransientSamples(out);
    return out;
}

}  // namespace

const char* validationMessage(Validation result) noexcept {
    switch (result) {
    case Validation::Ok:            return "ok";
    case Validation::HpCutoffRange: return "高通截止频率必须大于 0 且小于 125 MHz";
    case Validation::HpOrderRange:  return "高通阶数必须在 1 ~ 8 之间";
    case Validation::LpCutoffRange: return "低通截止频率必须大于 0 且小于 125 MHz";
    case Validation::LpOrderRange:  return "低通阶数必须在 1 ~ 8 之间";
    case Validation::BandOrder:     return "两路都启用时，低通截止频率必须严格大于高通截止频率";
    }
    return "未知的前端滤波参数错误";
}

Validation validate(const Config& config) noexcept {
    // 截止频率与阶数对两路都按 3.4 独立检查（无论该路是否启用），避免停用路
    // 留下越界值后重新启用时才暴露。
    if (!(config.hpCutoffMhz > 0.0) || !(config.hpCutoffMhz < kNyquistMhz))
        return Validation::HpCutoffRange;
    if (config.hpOrder < kMinOrder || config.hpOrder > kMaxOrder)
        return Validation::HpOrderRange;
    if (!(config.lpCutoffMhz > 0.0) || !(config.lpCutoffMhz < kNyquistMhz))
        return Validation::LpCutoffRange;
    if (config.lpOrder < kMinOrder || config.lpOrder > kMaxOrder)
        return Validation::LpOrderRange;
    if (config.hpEnable && config.lpEnable &&
        !(config.lpCutoffMhz > config.hpCutoffMhz))
        return Validation::BandOrder;
    return Validation::Ok;
}

BoundaryLine fitBoundaryLine(const float* x, std::size_t n, bool reverse, Scratch& scratch) {
    if (!x || n == 0) return {};

    const std::size_t sampled = std::min(n, kMaxFitSubsamples);
    scratch.fitValues.resize(sampled);
    scratch.fitTimes.resize(sampled);
    scratch.fitScratch.resize(sampled);
    scratch.fitWeights.resize(sampled);
    double* const values = scratch.fitValues.data();
    double* const times = scratch.fitTimes.data();
    double* const buffer = scratch.fitScratch.data();
    double* const residuals = scratch.fitWeights.data();

    // Round a uniform grid including both endpoints. For subsampling, the
    // number of intervals is odd, so paired indices sum exactly to n - 1.
    const std::size_t intervals = kMaxFitSubsamples - 1;
    const std::size_t step = (n - 1) / intervals;
    const std::size_t remainder = (n - 1) % intervals;
    std::size_t count = 0;
    for (std::size_t i = 0; i < sampled; ++i) {
        const std::size_t index = n <= sampled
            ? i : i * step + (i * remainder + intervals / 2) / intervals;
        const double value = x[reverse ? n - 1 - index : index];
        if (std::isfinite(value)) {
            values[count] = value;
            times[count] = static_cast<double>(index);
            ++count;
        }
    }
    if (count < 2) return {count == 1 ? values[0] : 0.0, 0.0};

    const auto range = std::minmax_element(values, values + count);
    if (*range.first == *range.second) return {*range.first, 0.0};
    const double slopeLimit = 2.0 * (*range.second - *range.first) / static_cast<double>(n - 1);

    BoundaryLine line{copiedMedian(values, count, buffer), 0.0};
    for (std::size_t i = 0; i < count; ++i) buffer[i] = std::abs(values[i] - line.level);
    double mad = median(buffer, count);
    if (mad == 0.0) return line;

    const std::size_t third = std::max<std::size_t>(1, count / 3);
    const std::size_t lastThird = count - third;
    const std::size_t lowerMiddle = (third - 1) / 2;
    const std::size_t upperMiddle = third / 2;
    const double leftTime = 0.5 * (times[lowerMiddle] + times[upperMiddle]);
    const double rightTime = 0.5 * (times[lastThird + lowerMiddle] + times[lastThird + upperMiddle]);
    const double leftLevel = copiedMedian(values, third, buffer);
    const double rightLevel = copiedMedian(values + lastThird, third, buffer);
    BoundaryLine trend{0.0, std::clamp((rightLevel - leftLevel) / (rightTime - leftTime),
                                     -slopeLimit, slopeLimit)};
    calculateResiduals(trend, values, times, count, residuals);
    trend.level = copiedMedian(residuals, count, buffer);
    for (std::size_t i = 0; i < count; ++i) buffer[i] = std::abs(residuals[i] - trend.level);
    const double trendMad = median(buffer, count);
    if (trendMad < mad) {
        line = trend;
        mad = trendMad;
    }

    const double timeCenter = 0.5 * static_cast<double>(n - 1);
    for (int iteration = 0; iteration < kFitIterations && mad > 0.0; ++iteration) {
        calculateResiduals(line, values, times, count, residuals);
        if (iteration > 0) mad = residualMad(residuals, count, buffer);
        if (mad == 0.0) break;

        const double threshold = kTukeyMadScale * mad;
        double weightSum = 0.0;
        double timeSum = 0.0;
        double timeSquaredSum = 0.0;
        double residualSum = 0.0;
        double timeResidualSum = 0.0;
        for (std::size_t i = 0; i < count; ++i) {
            if (std::abs(residuals[i]) >= threshold) continue;
            const double scaled = residuals[i] / threshold;
            const double taper = 1.0 - scaled * scaled;
            const double weight = taper * taper;
            const double time = times[i] - timeCenter;
            weightSum += weight;
            timeSum += weight * time;
            timeSquaredSum += weight * time * time;
            residualSum += weight * residuals[i];
            timeResidualSum += weight * time * residuals[i];
        }

        const double determinant = weightSum * timeSquaredSum - timeSum * timeSum;
        if (determinant <= 0.0) break;
        const double slopeChange = (weightSum * timeResidualSum - timeSum * residualSum) / determinant;
        const double slope = std::clamp(line.slope + slopeChange, -slopeLimit, slopeLimit);
        const double level = line.level + residualSum / weightSum
                             - (slope - line.slope) * (timeCenter + timeSum / weightSum);
        if (level == line.level && slope == line.slope) break;
        line = {level, slope};
    }
    return line;
}

std::size_t extensionLength(std::size_t n, const Coefficients& coeff) noexcept {
    if (n < 2) return 0;
    const std::size_t guard = std::min(coeff.transientSamples, kMaxGuardSamples);
    return coeff.highpass ? guard : std::min(guard, n - 1);
}

std::vector<float> evenReflectExtend(const float* x, std::size_t n, std::size_t L) {
    if (n == 0) return {};
    if (L > n - 1) throw std::invalid_argument("extension length must be <= n - 1");
    std::vector<float> out(n + 2 * L);
    float* const samples = out.data() + L;
    std::copy_n(x, n, samples);
    fillEvenGuards(samples, n, L);
    return out;
}

Coefficients designLowpass(int order, double cutoffHz) {
    return designPath(false, order, cutoffHz);
}

Coefficients designHighpass(int order, double cutoffHz) {
    return designPath(true, order, cutoffHz);
}

void filterForward(const Coefficients& coeff, float* x, std::size_t n) {
    if (n == 0 || !x) return;
    for (const Section& section : coeff.sections) filterSection<false>(section, x, n, {});
}

void filtfilt(const Coefficients& coeff, float* x, std::size_t n) {
    if (coeff.empty()) return;
    Scratch scratch;
    filterRecord(x, n, coeff.highpass ? &coeff : nullptr, coeff.highpass ? nullptr : &coeff, scratch);
}

Bank::Bank(const Config& config) : config_(config) {
    if (validate(config) != Validation::Ok)
        throw std::invalid_argument("frontend filter config rejected by validation");
    // 未启用的路不做系数设计，也不做运算（任务 3.3）。
    if (config.hpEnable) {
        hp_ = designHighpass(config.hpOrder, config.hpCutoffMhz * 1e6);
        if (hp_.empty())
            throw std::runtime_error("frontend highpass design produced no sections");
    }
    if (config.lpEnable) {
        lp_ = designLowpass(config.lpOrder, config.lpCutoffMhz * 1e6);
        if (lp_.empty())
            throw std::runtime_error("frontend lowpass design produced no sections");
    }
}

bool Bank::apply(float* x, std::size_t n) const {
    Scratch scratch;
    return apply(x, n, scratch);
}

bool Bank::apply(float* x, std::size_t n, Scratch& scratch) const {
    return filterRecord(x, n, hp_.empty() ? nullptr : &hp_, lp_.empty() ? nullptr : &lp_, scratch);
}

}  // namespace frontend_filter
