// ─────────────────────────────────────────────────────────────────────────────
// GestureRecognizer.cpp — Thin C++ facade over Rust `fuyukit_algo_rs::gesture`
//
// All direction quantization, segment simplification, RDP corner analysis,
// multi-prototype shape similarity scoring, compiled template matching,
// path refinement, and scribble cancellation run in memory-safe Rust
// (`src/algo_rs/src/gesture.rs`). `GestureRecognizer.h` stays unchanged.
// ─────────────────────────────────────────────────────────────────────────────

#include "gesture/GestureRecognizer.h"
#include "algo_rs/FuyuKitAlgoFfi.h"
#include "core/logger/Logger.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace tools3000::gesture {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr int kMaxTurnSegmentDistancePx = 16;

struct DirectionSegment {
    Direction dir = Direction::None;
    double length = 1.0;
    double dx = 0.0;
    double dy = 0.0;
};

double circularDeltaDeg(double a, double b) noexcept {
    double d = std::fabs(a - b);
    d = std::fmod(d, 360.0);
    if (d > 180.0) d = 360.0 - d;
    return d;
}

double directionCenterDeg(Direction dir) noexcept {
    switch (dir) {
        case Direction::Right:     return 0.0;
        case Direction::UpRight:   return 45.0;
        case Direction::Up:        return 90.0;
        case Direction::UpLeft:    return 135.0;
        case Direction::Left:      return 180.0;
        case Direction::DownLeft:  return 225.0;
        case Direction::Down:      return 270.0;
        case Direction::DownRight: return 315.0;
        default:                   return 0.0;
    }
}

double segmentVectorAngleDeg(double dx, double dy) noexcept {
    double rad = std::atan2(-dy, dx);
    if (rad < 0.0) rad += 2.0 * kPi;
    return rad * 180.0 / kPi;
}

FkaCompiledTemplateInfo toFfiInfo(const CompiledShapeTemplate& tpl) noexcept {
    FkaCompiledTemplateInfo info{};
    info.segment_count = tpl.segmentCount;
    info.template_abs_turn_deg = tpl.templateAbsTurnDeg;
    info.prototype_count = tpl.prototypeCount;
    const size_t n = (std::min)(tpl.prototypeCount, tpl.prototypes.size());
    for (size_t i = 0; i < n; ++i) {
        const auto& src = tpl.prototypes[i];
        auto& dst = info.prototypes[i];
        for (size_t k = 0; k < kGestureShapeSampleCount; ++k) {
            dst.norm_poly[k] = {src.normPoly[k].x, src.normPoly[k].y};
            dst.norm_arc[k] = {src.normArc[k].x, src.normArc[k].y};
        }
        dst.template_straightness = src.templateStraightness;
        dst.has_poly = src.hasPoly ? 1 : 0;
        dst.has_arc = src.hasArc ? 1 : 0;
    }
    return info;
}

CompiledShapeTemplate fromFfiInfo(const std::string& code,
                                  const std::string& bareDirection,
                                  const FkaCompiledTemplateInfo& info) {
    CompiledShapeTemplate tpl{};
    tpl.code = code;
    tpl.bareDirection = bareDirection;
    tpl.segmentCount = info.segment_count;
    tpl.templateAbsTurnDeg = info.template_abs_turn_deg;
    tpl.prototypeCount = (std::min)(info.prototype_count, tpl.prototypes.size());
    for (size_t i = 0; i < tpl.prototypeCount; ++i) {
        const auto& src = info.prototypes[i];
        auto& dst = tpl.prototypes[i];
        for (size_t k = 0; k < kGestureShapeSampleCount; ++k) {
            dst.normPoly[k] = {src.norm_poly[k].x, src.norm_poly[k].y};
            dst.normArc[k] = {src.norm_arc[k].x, src.norm_arc[k].y};
        }
        dst.templateStraightness = src.template_straightness;
        dst.hasPoly = (src.has_poly != 0);
        dst.hasArc = (src.has_arc != 0);
    }
    return tpl;
}

std::vector<DirectionSegment> simplifySegmentsDetailed(
    const std::vector<DirectionSegment>& raw,
    const std::vector<TrackPoint>* rawPts,
    double dpiScale,
    double angleToleranceDeg,
    ProfileRecognitionHints hints) {
    if (raw.empty()) return {};
    std::vector<FkaDirectionSegment> inSegs;
    inSegs.reserve(raw.size());
    for (const auto& s : raw) {
        FkaDirectionSegment fs{};
        fs.dir = static_cast<uint8_t>(s.dir);
        fs.length = s.length;
        fs.dx = s.dx;
        fs.dy = s.dy;
        inSegs.push_back(fs);
    }
    const FkaTrackPoint* ptsPtr = (rawPts && !rawPts->empty())
        ? reinterpret_cast<const FkaTrackPoint*>(rawPts->data())
        : nullptr;
    const size_t ptCount = (rawPts) ? rawPts->size() : 0;
    static_assert(sizeof(TrackPoint) == sizeof(FkaTrackPoint));

    size_t outCount = 0;
    FkaDirectionSegment* outPtr = fka_ges_simplify_segments(
        inSegs.data(), inSegs.size(),
        ptsPtr, ptCount,
        dpiScale, angleToleranceDeg, hints.activeDiagonalMask,
        &outCount);

    std::vector<DirectionSegment> result;
    if (outPtr && outCount > 0) {
        result.reserve(outCount);
        for (size_t i = 0; i < outCount; ++i) {
            result.push_back(DirectionSegment{
                static_cast<Direction>(outPtr[i].dir),
                outPtr[i].length,
                outPtr[i].dx,
                outPtr[i].dy,
            });
        }
        fka_ges_free_segments(outPtr, outCount);
    }
    return result;
}

std::vector<Direction> dirsFromSegments(const std::vector<DirectionSegment>& segs) {
    std::vector<Direction> out;
    out.reserve(segs.size());
    for (const auto& s : segs) out.push_back(s.dir);
    return out;
}

std::vector<DirectionSegment> segmentsFrom(const std::vector<Direction>& dirs,
                                           const std::vector<double>& lengths,
                                           const std::vector<TrackPoint>& deltas,
                                           Direction currentDir,
                                           double currentLen,
                                           TrackPoint currentDelta) {
    std::vector<DirectionSegment> segs;
    segs.reserve(dirs.size() + 1);
    for (size_t i = 0; i < dirs.size(); ++i) {
        const TrackPoint delta = (i < deltas.size()) ? deltas[i] : TrackPoint{0, 0};
        segs.push_back({
            dirs[i],
            i < lengths.size() ? lengths[i] : 1.0,
            static_cast<double>(delta.x),
            static_cast<double>(delta.y),
        });
    }
    if (currentDir != Direction::None && (segs.empty() || segs.back().dir != currentDir)) {
        segs.push_back({
            currentDir,
            (std::max)(currentLen, 1.0),
            static_cast<double>(currentDelta.x),
            static_cast<double>(currentDelta.y),
        });
    }
    return segs;
}

std::vector<RecognizedSegmentInfo> toSegmentDiagnostics(const std::vector<DirectionSegment>& segs) {
    std::vector<RecognizedSegmentInfo> out;
    out.reserve(segs.size());
    for (const auto& s : segs) {
        double angleDeg = directionCenterDeg(s.dir);
        if (std::hypot(s.dx, s.dy) >= 1.0) {
            angleDeg = segmentVectorAngleDeg(s.dx, s.dy);
        }
        out.push_back(RecognizedSegmentInfo{s.dir, s.length, angleDeg});
    }
    return out;
}

std::vector<RecognizedSegmentInfo> rebuildDiagnosticsForRefinedCode(
    const std::vector<Direction>& refinedDirs,
    const std::vector<TrackPoint>& pts,
    const std::vector<DirectionSegment>& originalSimplified) {
    if (refinedDirs.size() == 1) {
        double totalLen = 0.0;
        for (const auto& seg : originalSimplified) totalLen += seg.length;
        double angleDeg = directionCenterDeg(refinedDirs[0]);
        if (pts.size() >= 2) {
            const double dx = static_cast<double>(pts.back().x - pts.front().x);
            const double dy = static_cast<double>(pts.back().y - pts.front().y);
            if (std::hypot(dx, dy) >= 1.0) {
                angleDeg = segmentVectorAngleDeg(dx, dy);
                if (totalLen < 1.0) totalLen = std::hypot(dx, dy);
            }
        }
        return {RecognizedSegmentInfo{refinedDirs[0], (std::max)(totalLen, 1.0), angleDeg}};
    }
    if (refinedDirs.size() == 2 && pts.size() >= 3) {
        const double sx = static_cast<double>(pts.front().x);
        const double sy = static_cast<double>(pts.front().y);
        const double abx = static_cast<double>(pts.back().x) - sx;
        const double aby = static_cast<double>(pts.back().y) - sy;
        const double abLen = std::hypot(abx, aby);
        size_t cornerIdx = pts.size() / 2;
        double bestDist = -1.0;
        for (size_t i = 1; i + 1 < pts.size(); ++i) {
            const double px = static_cast<double>(pts[i].x) - sx;
            const double py = static_cast<double>(pts[i].y) - sy;
            const double d = (abLen > 1e-6) ? (std::fabs(px * aby - py * abx) / abLen) : std::hypot(px, py);
            if (d > bestDist) {
                bestDist = d;
                cornerIdx = i;
            }
        }
        const double dx1 = static_cast<double>(pts[cornerIdx].x - pts.front().x);
        const double dy1 = static_cast<double>(pts[cornerIdx].y - pts.front().y);
        const double dx2 = static_cast<double>(pts.back().x - pts[cornerIdx].x);
        const double dy2 = static_cast<double>(pts.back().y - pts[cornerIdx].y);
        const double l1 = (std::max)(std::hypot(dx1, dy1), 1.0);
        const double l2 = (std::max)(std::hypot(dx2, dy2), 1.0);
        return {
            RecognizedSegmentInfo{refinedDirs[0], l1, l1 > 1.0 ? segmentVectorAngleDeg(dx1, dy1) : directionCenterDeg(refinedDirs[0])},
            RecognizedSegmentInfo{refinedDirs[1], l2, l2 > 1.0 ? segmentVectorAngleDeg(dx2, dy2) : directionCenterDeg(refinedDirs[1])},
        };
    }
    std::vector<RecognizedSegmentInfo> fallback;
    fallback.reserve(refinedDirs.size());
    for (Direction d : refinedDirs) {
        fallback.push_back(RecognizedSegmentInfo{d, 1.0, directionCenterDeg(d)});
    }
    return fallback;
}

std::string formatSegmentDiagnosticList(const std::vector<RecognizedSegmentInfo>& segs, bool withAngle) {
    std::string out = "[";
    for (size_t i = 0; i < segs.size(); ++i) {
        if (i > 0) out += ",";
        out += directionToCode(segs[i].dir);
        out += ":";
        out += std::to_string(static_cast<int>(std::lround(segs[i].length)));
        out += "px";
        if (withAngle) {
            out += "(";
            out += std::to_string(static_cast<int>(std::lround(segs[i].angleDeg)));
            out += "deg)";
        }
    }
    out += "]";
    return out;
}

}  // namespace

std::vector<CompiledShapeTemplate> compileGestureShapeTemplates(
    const std::vector<ShapeMatchCandidate>& candidates) {
    std::vector<CompiledShapeTemplate> out;
    out.reserve(candidates.size());
    for (const auto& cand : candidates) {
        if (cand.code.empty() || cand.bareDirection.empty()) continue;
        FkaCompiledTemplateInfo info{};
        if (fka_ges_compile_shape_template(
                cand.bareDirection.data(), cand.bareDirection.size(), &info) &&
            info.segment_count >= 2 && info.prototype_count > 0) {
            out.push_back(fromFfiInfo(cand.code, cand.bareDirection, info));
        }
    }
    return out;
}

int computeGestureShapeSimilarity(const std::vector<TrackPoint>& rawPoints,
                                  const std::string& bareDirectionCode) noexcept {
    if (rawPoints.size() < 2 || bareDirectionCode.empty()) return 0;
    return fka_ges_compute_shape_similarity(
        reinterpret_cast<const FkaTrackPoint*>(rawPoints.data()),
        rawPoints.size(),
        bareDirectionCode.data(),
        bareDirectionCode.size());
}

std::optional<ShapeMatchResult> matchBestCompiledGestureShape(
    const std::vector<TrackPoint>& rawPoints,
    const std::vector<CompiledShapeTemplate>& compiledTemplates,
    int thresholdPercent,
    int minSegmentDistance,
    ShapeMatchDiagnostics* outDiagnostics,
    double dpiScale) noexcept {
    if (outDiagnostics) {
        *outDiagnostics = ShapeMatchDiagnostics{};
    }
    if (rawPoints.size() < 2 || compiledTemplates.empty()) {
        return std::nullopt;
    }
    try {
        std::vector<FkaCompiledTemplateInfo> infos;
        std::vector<const char*> barePtrs;
        std::vector<size_t> bareLens;
        infos.reserve(compiledTemplates.size());
        barePtrs.reserve(compiledTemplates.size());
        bareLens.reserve(compiledTemplates.size());
        for (const auto& tpl : compiledTemplates) {
            infos.push_back(toFfiInfo(tpl));
            barePtrs.push_back(tpl.bareDirection.data());
            bareLens.push_back(tpl.bareDirection.size());
        }

        FkaShapeMatchDiag diag{};
        const int32_t matched = fka_ges_match_compiled_shapes(
            reinterpret_cast<const FkaTrackPoint*>(rawPoints.data()),
            rawPoints.size(),
            infos.data(),
            barePtrs.data(),
            bareLens.data(),
            infos.size(),
            thresholdPercent,
            minSegmentDistance,
            dpiScale,
            &diag);

        if (outDiagnostics) {
            outDiagnostics->top1Code = (diag.top1_index >= 0 && static_cast<size_t>(diag.top1_index) < compiledTemplates.size())
                ? compiledTemplates[static_cast<size_t>(diag.top1_index)].code
                : std::string{};
            outDiagnostics->top1Percent = diag.top1_percent;
            outDiagnostics->top2Code = (diag.top2_index >= 0 && static_cast<size_t>(diag.top2_index) < compiledTemplates.size())
                ? compiledTemplates[static_cast<size_t>(diag.top2_index)].code
                : std::string{};
            outDiagnostics->top2Percent = diag.top2_percent;
            outDiagnostics->rejectedByAmbiguity = (diag.rejected_by_ambiguity != 0);
        }
        if (!matched || diag.top1_index < 0 || static_cast<size_t>(diag.top1_index) >= compiledTemplates.size()) {
            return std::nullopt;
        }
        const std::string runnerUp = (diag.top2_index >= 0 && static_cast<size_t>(diag.top2_index) < compiledTemplates.size())
            ? compiledTemplates[static_cast<size_t>(diag.top2_index)].code
            : std::string{};
        return ShapeMatchResult{
            compiledTemplates[static_cast<size_t>(diag.top1_index)].code,
            diag.top1_percent,
            runnerUp,
            diag.top2_percent,
        };
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<ShapeMatchResult> matchBestGestureShape(
    const std::vector<TrackPoint>& rawPoints,
    const std::vector<ShapeMatchCandidate>& candidates,
    int thresholdPercent,
    int minSegmentDistance,
    ShapeMatchDiagnostics* outDiagnostics,
    double dpiScale) noexcept {
    if (outDiagnostics) {
        *outDiagnostics = ShapeMatchDiagnostics{};
    }
    const int threshold = (std::clamp)(thresholdPercent, 50, 100);
    if (threshold >= 100 || rawPoints.size() < 2 || candidates.empty()) {
        return std::nullopt;
    }
    try {
        const auto compiled = compileGestureShapeTemplates(candidates);
        return matchBestCompiledGestureShape(
            rawPoints, compiled, thresholdPercent, minSegmentDistance, outDiagnostics, dpiScale);
    } catch (...) {
        return std::nullopt;
    }
}

std::string refineCodeWithPath(const std::string& code,
                               const std::vector<TrackPoint>& pts,
                               int minSegmentDistance,
                               double dpiScale,
                               ProfileRecognitionHints hints) noexcept {
    if (code.empty() || pts.size() < 3) {
        return code;
    }
    size_t outLen = 0;
    char* ptr = fka_ges_refine_code(
        code.data(), code.size(),
        reinterpret_cast<const FkaTrackPoint*>(pts.data()), pts.size(),
        minSegmentDistance, dpiScale, hints.activeDiagonalMask,
        &outLen);
    if (!ptr || outLen == 0) {
        return code;
    }
    try {
        std::string out(ptr, outLen);
        fka_free_bytes(reinterpret_cast<uint8_t*>(ptr), outLen);
        return out;
    } catch (...) {
        fka_free_bytes(reinterpret_cast<uint8_t*>(ptr), outLen);
        return code;
    }
}

double GestureRecognizer::effectiveDpiScale() const noexcept {
    return fka_ges_clamp_dpi(m_config.dpiScale);
}

double GestureRecognizer::scaledMinSegmentDistancePx() const noexcept {
    return fka_ges_scaled_min_seg_px(m_config.minSegmentDistance, m_config.dpiScale);
}

bool GestureRecognizer::isAdvancing(Direction dir, const TrackPoint& peak, const TrackPoint& current) const noexcept {
    return fka_ges_is_advancing(
        static_cast<uint8_t>(dir),
        peak.x, peak.y, current.x, current.y,
        m_config.angleToleranceDeg,
        m_config.profileHints.activeDiagonalMask) != 0;
}

GestureRecognizer::GestureRecognizer(const RecognizerConfig& config)
    : m_config(config) {
    m_points.reserve(kMaxPoints);
    m_directions.reserve(16);
    m_segmentLengths.reserve(16);
    m_segmentDeltas.reserve(16);
    m_cachedEval.directions.reserve(16);
    m_cachedEval.simplifiedSegments.reserve(16);
}

void GestureRecognizer::reset() {
    m_points.clear();
    m_directions.clear();
    m_segmentLengths.clear();
    m_segmentDeltas.clear();
    m_currentDirection = Direction::None;
    m_hasSegmentStart = false;
    m_exceededMaxComplexity = false;
    m_segmentStart = {0, 0};
    m_peakPoint = {0, 0};
    m_dirsDirty = true;
    m_hasCachedEval = false;
    m_cachedEval.code.clear();
    m_cachedEval.directions.clear();
    m_cachedEval.simplifiedSegments.clear();
    m_cachedEval.refinedByPath = false;
    m_cachedPackedDirections = 0;
    m_lastPeakPoint = {0, 0};
    m_lastEndPoint = {0, 0};
}

void GestureRecognizer::updateProfileHints(ProfileRecognitionHints hints) {
    if (m_config.profileHints == hints) {
        return;
    }
    m_config.profileHints = hints;
    if (m_points.empty()) {
        m_dirsDirty = true;
        m_hasCachedEval = false;
        return;
    }
    const bool wasExceeded = m_exceededMaxComplexity;
    std::vector<TrackPoint> savedPoints;
    savedPoints.swap(m_points);
    m_points.reserve(kMaxPoints);
    reset();
    for (const auto& pt : savedPoints) {
        addPoint(pt.x, pt.y);
    }
    if (wasExceeded) {
        m_exceededMaxComplexity = true;
    }
}

void GestureRecognizer::addPoint(int x, int y) {
    const double s = effectiveDpiScale();
    const double minSampleDist = (std::max)(static_cast<double>(m_config.samplingInterval) * s, 1.0);
    if (!m_points.empty()) {
        if (calculateDistance(m_points.back().x, m_points.back().y, x, y) < minSampleDist) {
            return;
        }
    }
    if (m_points.size() < kMaxPoints) {
        m_points.push_back({x, y});
    } else {
        m_exceededMaxComplexity = true;
        m_points.back() = {x, y};
    }
    if (!m_hasSegmentStart) {
        m_segmentStart = {x, y};
        m_peakPoint = {x, y};
        m_hasSegmentStart = true;
        m_dirsDirty = true;
        return;
    }
    processPoints();
}

void GestureRecognizer::processPoints() {
    if (m_points.size() < 2 || !m_hasSegmentStart) return;
    const double s = effectiveDpiScale();
    const double minSegPx = scaledMinSegmentDistancePx();
    const double maxTurnPx = static_cast<double>(kMaxTurnSegmentDistancePx) * s;
    const auto& current = m_points.back();
    const double distFromPeak = calculateDistance(m_peakPoint.x, m_peakPoint.y, current.x, current.y);
    const double deadzone =
        (std::max)(static_cast<double>((std::max)(m_config.samplingInterval, 2)) * 2.0 * s, 4.0);

    if (m_currentDirection == Direction::None) {
        if (calculateDistance(m_segmentStart.x, m_segmentStart.y, current.x, current.y) < minSegPx) return;
        const Direction dir = angleToDirection(calculateAngle(m_segmentStart.x, m_segmentStart.y, current.x, current.y));
        if (dir != Direction::None) {
            m_currentDirection = dir;
            m_peakPoint = current;
            m_dirsDirty = true;
        }
        return;
    }
    if (distFromPeak < deadzone) return;
    if (isAdvancing(m_currentDirection, m_peakPoint, current)) {
        m_peakPoint = current;
        return;
    }

    const double baseTurnMinDist = (std::min)(minSegPx, maxTurnPx);
    if (distFromPeak >= baseTurnMinDist) {
        const Direction turnDir = angleToDirection(calculateAngle(m_peakPoint.x, m_peakPoint.y, current.x, current.y));
        if (turnDir != Direction::None && turnDir != m_currentDirection) {
            const double requiredTurnDist =
                fka_ges_is_adjacent_45(static_cast<uint8_t>(m_currentDirection), static_cast<uint8_t>(turnDir))
                    ? (std::max)(minSegPx, maxTurnPx)
                    : baseTurnMinDist;
            if (distFromPeak < requiredTurnDist) return;
            const size_t maxDirs = static_cast<size_t>((std::max)(m_config.maxDirections, 1));
            if (m_directions.size() + 1 < maxDirs) {
                const double len = calculateDistance(m_segmentStart.x, m_segmentStart.y, m_peakPoint.x, m_peakPoint.y);
                m_directions.push_back(m_currentDirection);
                m_segmentLengths.push_back((std::max)(len, 1.0));
                m_segmentDeltas.push_back({m_peakPoint.x - m_segmentStart.x, m_peakPoint.y - m_segmentStart.y});
                m_segmentStart = m_peakPoint;
                m_currentDirection = turnDir;
                m_peakPoint = current;
                m_dirsDirty = true;
            } else {
                m_exceededMaxComplexity = true;
            }
        }
    }
}

std::vector<Direction> GestureRecognizer::simplifyDirections(const std::vector<Direction>& raw) {
    std::vector<DirectionSegment> segs;
    segs.reserve(raw.size());
    for (auto d : raw) segs.push_back({d, 1.0, 0.0, 0.0});
    return dirsFromSegments(simplifySegmentsDetailed(segs, nullptr, 1.0, 22.5, {}));
}

std::string GestureResult::formatDiagnosticSummary() const {
    std::string summary;
    summary.reserve(160);
    summary += "raw=";
    summary += formatSegmentDiagnosticList(rawSegments, true);
    summary += ", simp=";
    summary += formatSegmentDiagnosticList(simplifiedSegments, false);
    summary += ", bbox=";
    summary += std::to_string(bboxWidth);
    summary += "x";
    summary += std::to_string(bboxHeight);
    summary += ", pathRefined=";
    summary += refinedByPath ? "true" : "false";
    return summary;
}

std::optional<GestureResult> GestureRecognizer::finalize() {
    if (isScribbleCanceled()) {
        LOG_INFO("手势识别: 检测到乱晃/原地反悔操作，已自动取消手势执行");
        return std::nullopt;
    }

    const double s = effectiveDpiScale();
    const double currentLen = calculateDistance(m_segmentStart.x, m_segmentStart.y, m_peakPoint.x, m_peakPoint.y);
    const TrackPoint currentDelta{m_peakPoint.x - m_segmentStart.x, m_peakPoint.y - m_segmentStart.y};
    auto rawSegs = segmentsFrom(
        m_directions, m_segmentLengths, m_segmentDeltas, m_currentDirection, currentLen, currentDelta);
    auto simplifiedSegs = simplifySegmentsDetailed(
        rawSegs, &m_points, s, m_config.angleToleranceDeg, m_config.profileHints);
    auto simplified = dirsFromSegments(simplifiedSegs);

    if (simplified.empty()) {
        LOG_TRACE("手势识别: 轨迹太短或无有效方向段, 点数={}", m_points.size());
        return std::nullopt;
    }

    GestureResult result;
    result.rawPoints = m_points;
    result.rawSegments = toSegmentDiagnostics(rawSegs);

    int minX = m_points[0].x, maxX = m_points[0].x;
    int minY = m_points[0].y, maxY = m_points[0].y;
    for (size_t i = 1; i < m_points.size(); ++i) {
        result.totalDistance += calculateDistance(
            m_points[i - 1].x, m_points[i - 1].y, m_points[i].x, m_points[i].y);
        minX = (std::min)(minX, m_points[i].x);
        maxX = (std::max)(maxX, m_points[i].x);
        minY = (std::min)(minY, m_points[i].y);
        maxY = (std::max)(maxY, m_points[i].y);
    }
    result.bboxWidth = maxX - minX;
    result.bboxHeight = maxY - minY;

    const std::string rawCode = directionsToCode(simplified);
    result.code = refineCodeWithPath(rawCode, m_points, m_config.minSegmentDistance, s, m_config.profileHints);
    result.refinedByPath = (result.code != rawCode);
    if (!result.refinedByPath) {
        result.directions = std::move(simplified);
        result.simplifiedSegments = toSegmentDiagnostics(simplifiedSegs);
    } else {
        result.directions = codeToDirections(result.code);
        result.simplifiedSegments = rebuildDiagnosticsForRefinedCode(result.directions, m_points, simplifiedSegs);
    }

    LOG_DEBUG("手势识别完成: code={}, arrows={}, 点数={}, 总距离={:.1f}px",
              result.code, result.toArrowString(), m_points.size(), result.totalDistance);

    return result;
}

const LiveGestureEvaluation& GestureRecognizer::currentEvaluation() const {
    const double s = effectiveDpiScale();
    const double cacheJitterThreshold = 4.0 * s;
    const bool hasPts = !m_points.empty();
    const TrackPoint endPt = hasPts ? m_points.back() : TrackPoint{0, 0};

    if (!m_dirsDirty && m_hasCachedEval) {
        const double peakDelta = calculateDistance(m_lastPeakPoint.x, m_lastPeakPoint.y, m_peakPoint.x, m_peakPoint.y);
        const double endDelta = hasPts ? calculateDistance(m_lastEndPoint.x, m_lastEndPoint.y, endPt.x, endPt.y) : 0.0;
        if (peakDelta < cacheJitterThreshold && endDelta < cacheJitterThreshold) {
            return m_cachedEval;
        }
    }

    const double currentLen = calculateDistance(m_segmentStart.x, m_segmentStart.y, m_peakPoint.x, m_peakPoint.y);
    const TrackPoint currentDelta{m_peakPoint.x - m_segmentStart.x, m_peakPoint.y - m_segmentStart.y};
    auto rawSegs = segmentsFrom(
        m_directions, m_segmentLengths, m_segmentDeltas, m_currentDirection, currentLen, currentDelta);
    auto simplifiedSegs = simplifySegmentsDetailed(
        rawSegs, &m_points, s, m_config.angleToleranceDeg, m_config.profileHints);
    auto simplified = dirsFromSegments(simplifiedSegs);

    std::string rawCode = directionsToCode(simplified);
    std::string finalCode = rawCode;
    bool refined = false;
    if ((simplified.size() == 1 || simplified.size() == 2) && m_points.size() >= 3) {
        finalCode = refineCodeWithPath(rawCode, m_points, m_config.minSegmentDistance, s, m_config.profileHints);
        if (finalCode != rawCode) {
            refined = true;
            simplified = codeToDirections(finalCode);
        }
    }

    m_cachedPackedDirections = packDirections(simplified);
    m_cachedEval.code = std::move(finalCode);
    m_cachedEval.refinedByPath = refined;
    m_cachedEval.simplifiedSegments = refined
        ? rebuildDiagnosticsForRefinedCode(simplified, m_points, simplifiedSegs)
        : toSegmentDiagnostics(simplifiedSegs);
    m_cachedEval.directions = std::move(simplified);
    m_lastPeakPoint = m_peakPoint;
    m_lastEndPoint = endPt;
    m_hasCachedEval = true;
    m_dirsDirty = false;
    return m_cachedEval;
}

const std::vector<Direction>& GestureRecognizer::currentDirections() const {
    return currentEvaluation().directions;
}

DirectionCodeBits GestureRecognizer::currentPackedDirections() const noexcept {
    currentEvaluation();
    return m_cachedPackedDirections;
}

bool GestureRecognizer::isScribbleCanceled() const {
    if (m_exceededMaxComplexity) return true;
    if (!m_config.enableScribbleCancel) return false;
    if (m_points.size() < 6) return false;

    std::vector<uint8_t> dirs;
    dirs.reserve(m_directions.size() + 1);
    for (Direction d : m_directions) {
        dirs.push_back(static_cast<uint8_t>(d));
    }
    if (m_currentDirection != Direction::None &&
        (m_directions.empty() || m_directions.back() != m_currentDirection)) {
        dirs.push_back(static_cast<uint8_t>(m_currentDirection));
    }

    return fka_ges_is_scribble_canceled(
        dirs.data(), dirs.size(),
        reinterpret_cast<const FkaTrackPoint*>(m_points.data()), m_points.size(),
        effectiveDpiScale()) != 0;
}

double GestureRecognizer::calculateAngle(int x1, int y1, int x2, int y2) {
    return std::atan2(-(y2 - y1), x2 - x1);
}

Direction GestureRecognizer::angleToDirection(double angleRad) const {
    return static_cast<Direction>(
        fka_ges_angle_to_dir(angleRad, m_config.angleToleranceDeg, m_config.profileHints.activeDiagonalMask));
}

double GestureRecognizer::calculateDistance(int x1, int y1, int x2, int y2) {
    double dx = static_cast<double>(x2 - x1);
    double dy = static_cast<double>(y2 - y1);
    return std::sqrt(dx * dx + dy * dy);
}

}  // namespace tools3000::gesture
