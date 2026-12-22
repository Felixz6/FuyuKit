#![forbid(unsafe_code)]
//! Safe Rust gesture recognition geometry, simplification, shape matching,
//! path refinement, and scribble-cancellation engine.
//!
//! 1:1 port of `src/gesture/GestureRecognizer.cpp`.

use std::f64::consts::PI;

pub const SHAPE_SAMPLE_COUNT: usize = 32;

// Direction numeric values match `tools3000::gesture::Direction` verbatim.
pub const DIR_NONE: u8 = 0;
pub const DIR_UP: u8 = 1;
pub const DIR_DOWN: u8 = 2;
pub const DIR_LEFT: u8 = 3;
pub const DIR_RIGHT: u8 = 4;
pub const DIR_UP_LEFT: u8 = 5;
pub const DIR_UP_RIGHT: u8 = 6;
pub const DIR_DOWN_LEFT: u8 = 7;
pub const DIR_DOWN_RIGHT: u8 = 8;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct TrackPoint {
    pub x: i32,
    pub y: i32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DirectionSegment {
    pub dir: u8,
    pub _pad: [u8; 7],
    pub length: f64,
    pub dx: f64,
    pub dy: f64,
}

impl DirectionSegment {
    #[inline]
    fn new(dir: u8, length: f64, dx: f64, dy: f64) -> Self {
        Self { dir, _pad: [0; 7], length, dx, dy }
    }
    #[inline]
    fn has_geometry(&self) -> bool {
        self.dx.hypot(self.dy) >= 1.0
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct ShapeSamplePoint {
    pub x: f64,
    pub y: f64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct CompiledShapePrototype {
    pub norm_poly: [ShapeSamplePoint; SHAPE_SAMPLE_COUNT],
    pub norm_arc: [ShapeSamplePoint; SHAPE_SAMPLE_COUNT],
    pub template_straightness: f64,
    pub has_poly: u8,
    pub has_arc: u8,
    pub _pad: [u8; 6],
}

impl Default for CompiledShapePrototype {
    fn default() -> Self {
        Self {
            norm_poly: [ShapeSamplePoint::default(); SHAPE_SAMPLE_COUNT],
            norm_arc: [ShapeSamplePoint::default(); SHAPE_SAMPLE_COUNT],
            template_straightness: 1.0,
            has_poly: 0,
            has_arc: 0,
            _pad: [0; 6],
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct CompiledTemplateInfo {
    pub segment_count: usize,
    pub template_abs_turn_deg: f64,
    pub prototypes: [CompiledShapePrototype; 4],
    pub prototype_count: usize,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct ShapeMatchDiag {
    pub top1_index: i32,
    pub top1_percent: i32,
    pub top2_index: i32,
    pub top2_percent: i32,
    pub rejected_by_ambiguity: u8,
    pub _pad: [u8; 3],
}

impl Default for ShapeMatchDiag {
    fn default() -> Self {
        Self {
            top1_index: -1,
            top1_percent: 0,
            top2_index: -1,
            top2_percent: 0,
            rejected_by_ambiguity: 0,
            _pad: [0; 3],
        }
    }
}

const BIT_UR: u8 = 1 << 0;
const BIT_UL: u8 = 1 << 1;
const BIT_DL: u8 = 1 << 2;
const BIT_DR: u8 = 1 << 3;

#[inline]
fn bit_for_diagonal(d: u8) -> u8 {
    match d {
        DIR_UP_RIGHT => BIT_UR,
        DIR_UP_LEFT => BIT_UL,
        DIR_DOWN_LEFT => BIT_DL,
        DIR_DOWN_RIGHT => BIT_DR,
        _ => 0,
    }
}

#[inline]
fn has_diagonal(mask: u8, d: u8) -> bool {
    (mask & bit_for_diagonal(d)) != 0
}

#[inline]
fn is_diagonal(d: u8) -> bool {
    matches!(d, DIR_UP_LEFT | DIR_UP_RIGHT | DIR_DOWN_LEFT | DIR_DOWN_RIGHT)
}

#[inline]
fn opposite_cardinal(d: u8) -> u8 {
    match d {
        DIR_UP => DIR_DOWN,
        DIR_DOWN => DIR_UP,
        DIR_LEFT => DIR_RIGHT,
        DIR_RIGHT => DIR_LEFT,
        _ => DIR_NONE,
    }
}

#[inline]
fn opposite_direction(d: u8) -> u8 {
    match d {
        DIR_UP => DIR_DOWN,
        DIR_DOWN => DIR_UP,
        DIR_LEFT => DIR_RIGHT,
        DIR_RIGHT => DIR_LEFT,
        DIR_UP_LEFT => DIR_DOWN_RIGHT,
        DIR_DOWN_RIGHT => DIR_UP_LEFT,
        DIR_UP_RIGHT => DIR_DOWN_LEFT,
        DIR_DOWN_LEFT => DIR_UP_RIGHT,
        _ => DIR_NONE,
    }
}

#[inline]
pub fn clamp_dpi_scale(dpi_scale: f64) -> f64 {
    if !dpi_scale.is_finite() {
        1.0
    } else {
        dpi_scale.clamp(1.0, 4.0)
    }
}

#[inline]
pub fn compute_scaled_min_segment_px(min_seg_dp: i32, dpi_scale: f64) -> f64 {
    let s = clamp_dpi_scale(dpi_scale);
    let base = min_seg_dp.max(1) as f64;
    if s <= 1.01 {
        return base;
    }
    if base <= 32.0 {
        return base * s;
    }
    (base * s).min(base.max(32.0 * s + (base - 32.0) * 0.5))
}

#[inline]
fn shared_cardinal_between_diagonals(d1: u8, d2: u8) -> u8 {
    match (d1, d2) {
        (DIR_DOWN_RIGHT, DIR_DOWN_LEFT) | (DIR_DOWN_LEFT, DIR_DOWN_RIGHT) => DIR_DOWN,
        (DIR_UP_RIGHT, DIR_UP_LEFT) | (DIR_UP_LEFT, DIR_UP_RIGHT) => DIR_UP,
        (DIR_DOWN_RIGHT, DIR_UP_RIGHT) | (DIR_UP_RIGHT, DIR_DOWN_RIGHT) => DIR_RIGHT,
        (DIR_DOWN_LEFT, DIR_UP_LEFT) | (DIR_UP_LEFT, DIR_DOWN_LEFT) => DIR_LEFT,
        _ => DIR_NONE,
    }
}

#[inline]
fn is_diagonal_corner_fillet(a: u8, b: u8, c: u8) -> bool {
    if !is_diagonal(a) || !is_diagonal(c) || a == c {
        return false;
    }
    let shared = shared_cardinal_between_diagonals(a, c);
    shared != DIR_NONE && b == shared
}

#[inline]
fn is_corner_fillet(a: u8, b: u8, c: u8) -> bool {
    matches!(
        (a, b, c),
        (DIR_DOWN, DIR_DOWN_RIGHT, DIR_RIGHT)
            | (DIR_RIGHT, DIR_DOWN_RIGHT, DIR_DOWN)
            | (DIR_DOWN, DIR_DOWN_LEFT, DIR_LEFT)
            | (DIR_LEFT, DIR_DOWN_LEFT, DIR_DOWN)
            | (DIR_UP, DIR_UP_RIGHT, DIR_RIGHT)
            | (DIR_RIGHT, DIR_UP_RIGHT, DIR_UP)
            | (DIR_UP, DIR_UP_LEFT, DIR_LEFT)
            | (DIR_LEFT, DIR_UP_LEFT, DIR_UP)
    )
}

#[inline]
fn circular_delta_deg(a: f64, b: f64) -> f64 {
    let mut d = (a - b).abs() % 360.0;
    if d > 180.0 {
        d = 360.0 - d;
    }
    d
}

#[inline]
fn direction_center_deg(dir: u8) -> f64 {
    match dir {
        DIR_RIGHT => 0.0,
        DIR_UP_RIGHT => 45.0,
        DIR_UP => 90.0,
        DIR_UP_LEFT => 135.0,
        DIR_LEFT => 180.0,
        DIR_DOWN_LEFT => 225.0,
        DIR_DOWN => 270.0,
        DIR_DOWN_RIGHT => 315.0,
        _ => 0.0,
    }
}

#[inline]
fn dir_to_code(dir: u8) -> &'static str {
    match dir {
        DIR_UP => "U",
        DIR_DOWN => "D",
        DIR_LEFT => "L",
        DIR_RIGHT => "R",
        DIR_UP_LEFT => "UL",
        DIR_UP_RIGHT => "UR",
        DIR_DOWN_LEFT => "DL",
        DIR_DOWN_RIGHT => "DR",
        _ => "",
    }
}

#[inline]
fn token_to_dir(tok: &str) -> u8 {
    match tok {
        "U" => DIR_UP,
        "D" => DIR_DOWN,
        "L" => DIR_LEFT,
        "R" => DIR_RIGHT,
        "UL" => DIR_UP_LEFT,
        "UR" => DIR_UP_RIGHT,
        "DL" => DIR_DOWN_LEFT,
        "DR" => DIR_DOWN_RIGHT,
        _ => DIR_NONE,
    }
}

pub fn code_to_directions(code: &str) -> Vec<u8> {
    let mut out = Vec::new();
    for tok in code.split('-') {
        let d = token_to_dir(tok);
        if d != DIR_NONE {
            out.push(d);
        }
    }
    out
}

#[inline]
fn segment_vector_angle_deg(dx: f64, dy: f64) -> f64 {
    let mut rad = (-dy).atan2(dx);
    if rad < 0.0 {
        rad += 2.0 * PI;
    }
    rad * 180.0 / PI
}

#[inline]
fn segment_angle_or_center_deg(seg: &DirectionSegment) -> f64 {
    if seg.has_geometry() {
        segment_vector_angle_deg(seg.dx, seg.dy)
    } else {
        direction_center_deg(seg.dir)
    }
}

#[inline]
pub fn angle_deg_to_dir_with_hints(angle_deg: f64, angle_tol_deg: f64, active_diag_mask: u8) -> u8 {
    let mut normalized = angle_deg % 360.0;
    if normalized < 0.0 {
        normalized += 360.0;
    }
    let cardinal_tol = if active_diag_mask != 0 {
        (angle_tol_deg + 1.0).clamp(18.0, 25.0)
    } else {
        (angle_tol_deg + 5.5).clamp(22.5, 32.0)
    };
    if circular_delta_deg(normalized, 0.0) <= cardinal_tol {
        return DIR_RIGHT;
    }
    if circular_delta_deg(normalized, 90.0) <= cardinal_tol {
        return DIR_UP;
    }
    if circular_delta_deg(normalized, 180.0) <= cardinal_tol {
        return DIR_LEFT;
    }
    if circular_delta_deg(normalized, 270.0) <= cardinal_tol {
        return DIR_DOWN;
    }
    if normalized < 90.0 {
        DIR_UP_RIGHT
    } else if normalized < 180.0 {
        DIR_UP_LEFT
    } else if normalized < 270.0 {
        DIR_DOWN_LEFT
    } else {
        DIR_DOWN_RIGHT
    }
}

#[inline]
pub fn angle_rad_to_dir(angle_rad: f64, angle_tol_deg: f64, active_diag_mask: u8) -> u8 {
    let mut rad = angle_rad;
    if rad < 0.0 {
        rad += 2.0 * PI;
    }
    angle_deg_to_dir_with_hints(rad * 180.0 / PI, angle_tol_deg, active_diag_mask)
}

#[inline]
pub fn is_advancing(
    dir: u8,
    peak_x: i32,
    peak_y: i32,
    cur_x: i32,
    cur_y: i32,
    angle_tol_deg: f64,
    active_diag_mask: u8,
) -> bool {
    let dx = (cur_x - peak_x) as f64;
    let dy = (cur_y - peak_y) as f64;
    let dist = (dx * dx + dy * dy).sqrt();
    if dist <= 0.5 {
        return true;
    }
    let mut angle = (-(cur_y - peak_y) as f64).atan2((cur_x - peak_x) as f64);
    if angle < 0.0 {
        angle += 2.0 * PI;
    }
    let deg = angle * 180.0 / PI;
    let cone = if active_diag_mask != 0 {
        if is_diagonal(dir) {
            (angle_tol_deg * 1.28).clamp(25.0, 30.0)
        } else {
            (angle_tol_deg * 1.30).clamp(26.0, 31.0)
        }
    } else if is_diagonal(dir) {
        (angle_tol_deg * 1.40).clamp(27.0, 33.0)
    } else {
        (angle_tol_deg * 1.55).clamp(30.0, 36.0)
    };
    circular_delta_deg(deg, direction_center_deg(dir)) <= cone
}

#[inline]
pub fn is_adjacent_45(a: u8, b: u8) -> bool {
    if a == DIR_NONE || b == DIR_NONE || a == b {
        return false;
    }
    circular_delta_deg(direction_center_deg(a), direction_center_deg(b)) <= 46.0
}

fn is_jitter_rebound(seg_a: &DirectionSegment, seg_b: &DirectionSegment, seg_c: &DirectionSegment, dpi_scale: f64) -> bool {
    let (a, b, c) = (seg_a.dir, seg_b.dir, seg_c.dir);
    if a != c || a == DIR_NONE {
        return false;
    }
    let s = clamp_dpi_scale(dpi_scale);
    let has_geom = seg_a.has_geometry() || seg_b.has_geometry() || seg_c.has_geometry();

    if opposite_direction(a) == b {
        let min_arm = seg_a.length.min(seg_c.length);
        return has_geom
            && seg_b.length > 1.5
            && seg_b.length <= 20.0 * s
            && min_arm >= 36.0 * s
            && seg_b.length < min_arm * 0.25;
    }
    let is_card_diag_card = matches!(
        (a, b),
        (DIR_DOWN, DIR_DOWN_RIGHT | DIR_DOWN_LEFT)
            | (DIR_UP, DIR_UP_RIGHT | DIR_UP_LEFT)
            | (DIR_LEFT, DIR_UP_LEFT | DIR_DOWN_LEFT)
            | (DIR_RIGHT, DIR_UP_RIGHT | DIR_DOWN_RIGHT)
    );
    let is_diag_card_diag = matches!(
        (a, b),
        (DIR_DOWN_RIGHT, DIR_DOWN | DIR_RIGHT)
            | (DIR_DOWN_LEFT, DIR_DOWN | DIR_LEFT)
            | (DIR_UP_RIGHT, DIR_UP | DIR_RIGHT)
            | (DIR_UP_LEFT, DIR_UP | DIR_LEFT)
    );
    if is_card_diag_card || is_diag_card_diag {
        if !has_geom {
            return true;
        }
        let max_arm = seg_a.length.max(seg_c.length);
        return seg_b.length <= 44.0 * s && seg_b.length < max_arm * 0.55;
    }
    false
}

#[inline]
fn complete_incomplete_fillet(known: u8, diagonal: u8) -> Option<u8> {
    match (diagonal, known) {
        (DIR_DOWN_RIGHT, DIR_DOWN) => Some(DIR_RIGHT),
        (DIR_DOWN_RIGHT, DIR_RIGHT) => Some(DIR_DOWN),
        (DIR_DOWN_LEFT, DIR_DOWN) => Some(DIR_LEFT),
        (DIR_DOWN_LEFT, DIR_LEFT) => Some(DIR_DOWN),
        (DIR_UP_RIGHT, DIR_UP) => Some(DIR_RIGHT),
        (DIR_UP_RIGHT, DIR_RIGHT) => Some(DIR_UP),
        (DIR_UP_LEFT, DIR_UP) => Some(DIR_LEFT),
        (DIR_UP_LEFT, DIR_LEFT) => Some(DIR_UP),
        _ => None,
    }
}

const SHARP_DIAG_PAIR_MIN_TILT_DEG: f64 = 10.0;
const ARC_ARM_DIAG_MERGE_MIN_TILT_DEG: f64 = 12.0;
const ARC_ARM_SHORT_BEND_MERGE_MIN_TILT_DEG: f64 = 8.0;
const ARC_ARM_SHORT_BEND_MAX_RATIO: f64 = 0.45;
const NARROW_CHEVRON_EACH_MIN_TILT_DEG: f64 = 15.0;
const NARROW_CHEVRON_TOTAL_SPREAD_DEG: f64 = 36.0;
const NARROW_CHEVRON_MIN_ARM_RATIO: f64 = 0.30;
const MAX_TURN_SEGMENT_DISTANCE_PX: i32 = 16;

const ADJ_TWO_SEG_COLLINEAR_MAX_DELTA_DEG: f64 = 34.0;
const STRICT_DIAG_ORTHO_MIN_TURN_DELTA_DEG: f64 = 38.0;
const STRICT_DIAG_ORTHO_MAX_TARGET_ERR_DEG: f64 = 36.0;
const STRICT_DIAG_ORTHO_MIN_END_TURN_DEG: f64 = 52.0;
const SHORT_TAIL_SKEW_MAX_DELTA_DEG: f64 = 28.0;
const SHORT_TAIL_SKEW_MAX_RATIO: f64 = 0.30;
const SHORT_HEAD_SKEW_MAX_RATIO: f64 = 0.22;

const SINGLE_DIAG_MAX_NET_ANGLE_ERR_DEG: f64 = 18.0;
const SINGLE_DIAG_TWO_SEG_DOMINANT_RATIO: f64 = 1.15;
const SINGLE_DIAG_TWO_SEG_MIN_STRAIGHTNESS: f64 = 0.92;
const SINGLE_DIAG_TWO_SEG_HIGH_STRAIGHTNESS: f64 = 0.955;
const SINGLE_DIAG_MIN_DIAG_SHARE: f64 = 0.42;
const SINGLE_DIAG_TRIPLET_MIN_STRAIGHTNESS: f64 = 0.925;
const SINGLE_DIAG_TRIPLET_DOMINANT_ARM_RATIO: f64 = 0.85;
const SINGLE_DIAG_PATH_MIN_STRAIGHTNESS: f64 = 0.93;
const SINGLE_DIAG_PATH_MAX_SAGITTA_RATIO: f64 = 0.145;
const SINGLE_DIAG_PATH_MAX_END_TURN_DEG: f64 = 46.0;

const SHALLOW_ARC_MAX_NET_ANGLE_ERR_DEG: f64 = 16.0;
const SHALLOW_ARC_MIN_STRAIGHTNESS: f64 = 0.945;
const SHALLOW_ARC_MAX_SAGITTA_RATIO: f64 = 0.135;
const SHALLOW_ARC_MAX_END_TURN_DEG: f64 = 42.0;
const SHALLOW_ARC_END_WINDOW_FRACTION: f64 = 0.35;

#[derive(Default)]
struct PolylineCornerMetrics {
    significant_corner_count: usize,
}

fn analyze_polyline_corners(pts: &[TrackPoint], dpi_scale: f64) -> PolylineCornerMetrics {
    let mut out = PolylineCornerMetrics::default();
    if pts.len() < 3 {
        return out;
    }
    let s = clamp_dpi_scale(dpi_scale);
    let net_dx = (pts[pts.len() - 1].x - pts[0].x) as f64;
    let net_dy = (pts[pts.len() - 1].y - pts[0].y) as f64;
    let chord = net_dx.hypot(net_dy);
    let mut total_len = 0.0;
    for i in 1..pts.len() {
        total_len += ((pts[i].x - pts[i - 1].x) as f64).hypot((pts[i].y - pts[i - 1].y) as f64);
    }
    if total_len < 12.0 * s {
        return out;
    }
    let eps = chord.max(total_len * 0.5).mul_add(0.085, 0.0).clamp(10.0 * s, 26.0 * s);
    let mut keep = vec![false; pts.len()];
    keep[0] = true;
    keep[pts.len() - 1] = true;

    let mut stack = vec![(0usize, pts.len() - 1)];
    while let Some((start, end)) = stack.pop() {
        if end <= start + 1 {
            continue;
        }
        let ax = pts[start].x as f64;
        let ay = pts[start].y as f64;
        let abx = pts[end].x as f64 - ax;
        let aby = pts[end].y as f64 - ay;
        let ab_len = abx.hypot(aby);

        let mut max_dist = -1.0;
        let mut split_idx = start;
        for i in (start + 1)..end {
            let px = pts[i].x as f64 - ax;
            let py = pts[i].y as f64 - ay;
            let dist = if ab_len > 1e-6 {
                (px * aby - py * abx).abs() / ab_len
            } else {
                px.hypot(py)
            };
            if dist > max_dist {
                max_dist = dist;
                split_idx = i;
            }
        }
        if max_dist > eps && split_idx > start && split_idx < end {
            keep[split_idx] = true;
            stack.push((start, split_idx));
            stack.push((split_idx, end));
        }
    }

    let verts: Vec<TrackPoint> = pts
        .iter()
        .enumerate()
        .filter_map(|(i, &p)| if keep[i] { Some(p) } else { None })
        .collect();
    if verts.len() < 3 {
        return out;
    }
    let min_arm_len = (16.0 * s).max(total_len * 0.12);
    for i in 1..(verts.len() - 1) {
        let dx1 = (verts[i].x - verts[i - 1].x) as f64;
        let dy1 = (verts[i].y - verts[i - 1].y) as f64;
        let dx2 = (verts[i + 1].x - verts[i].x) as f64;
        let dy2 = (verts[i + 1].y - verts[i].y) as f64;
        let l1 = dx1.hypot(dy1);
        let l2 = dx2.hypot(dy2);
        if l1 < 4.0 * s || l2 < 4.0 * s {
            continue;
        }
        let turn = circular_delta_deg(segment_vector_angle_deg(dx1, dy1), segment_vector_angle_deg(dx2, dy2));
        if turn >= 36.0 && l1 >= min_arm_len && l2 >= min_arm_len {
            out.significant_corner_count += 1;
        }
    }
    out
}

#[derive(Default)]
struct PathDiagonalMetrics {
    valid: bool,
    chord: f64,
    total_len: f64,
    straightness: f64,
    sagitta_ratio: f64,
    net_angle_deg: f64,
    end_turn_deg: f64,
}

fn compute_path_diagonal_metrics(pts: &[TrackPoint]) -> PathDiagonalMetrics {
    let mut m = PathDiagonalMetrics {
        valid: false,
        chord: 0.0,
        total_len: 0.0,
        straightness: 0.0,
        sagitta_ratio: 1.0,
        net_angle_deg: 0.0,
        end_turn_deg: 180.0,
    };
    if pts.len() < 4 {
        return m;
    }
    let first = pts[0];
    let last = pts[pts.len() - 1];
    let net_dx = (last.x - first.x) as f64;
    let net_dy = (last.y - first.y) as f64;
    let chord = net_dx.hypot(net_dy);
    if chord < 1.0 {
        return m;
    }
    let mut cum_len = Vec::with_capacity(pts.len());
    cum_len.push(0.0);
    let mut total_len = 0.0;
    let mut max_perp = 0.0;
    for i in 1..pts.len() {
        let seg_dx = (pts[i].x - pts[i - 1].x) as f64;
        let seg_dy = (pts[i].y - pts[i - 1].y) as f64;
        total_len += seg_dx.hypot(seg_dy);
        cum_len.push(total_len);
        let px = (pts[i].x - first.x) as f64;
        let py = (pts[i].y - first.y) as f64;
        let perp = (px * net_dy - py * net_dx).abs() / chord;
        if perp > max_perp {
            max_perp = perp;
        }
    }
    if total_len < 1.0 {
        return m;
    }
    let start_target = total_len * SHALLOW_ARC_END_WINDOW_FRACTION;
    let end_target = total_len * (1.0 - SHALLOW_ARC_END_WINDOW_FRACTION);
    let mut start_idx = 1;
    while start_idx + 1 < pts.len() && cum_len[start_idx] < start_target {
        start_idx += 1;
    }
    let mut end_idx = pts.len() - 2;
    while end_idx > 0 && cum_len[end_idx] > end_target {
        end_idx -= 1;
    }
    let head_dx = (pts[start_idx].x - first.x) as f64;
    let head_dy = (pts[start_idx].y - first.y) as f64;
    let tail_dx = (last.x - pts[end_idx].x) as f64;
    let tail_dy = (last.y - pts[end_idx].y) as f64;
    if head_dx.hypot(head_dy) < 4.0 || tail_dx.hypot(tail_dy) < 4.0 {
        return m;
    }
    m.valid = true;
    m.chord = chord;
    m.total_len = total_len;
    m.straightness = chord / total_len;
    m.sagitta_ratio = max_perp / chord;
    m.net_angle_deg = segment_vector_angle_deg(net_dx, net_dy);
    m.end_turn_deg = circular_delta_deg(
        segment_vector_angle_deg(head_dx, head_dy),
        segment_vector_angle_deg(tail_dx, tail_dy),
    );
    m
}

fn path_allows_single_diagonal(pts: Option<&[TrackPoint]>, target_diag: u8) -> bool {
    let Some(p) = pts else { return true };
    if p.len() < 4 {
        return true;
    }
    let m = compute_path_diagonal_metrics(p);
    if !m.valid {
        return true;
    }
    circular_delta_deg(m.net_angle_deg, direction_center_deg(target_diag)) <= SINGLE_DIAG_MAX_NET_ANGLE_ERR_DEG
        && m.straightness >= SINGLE_DIAG_PATH_MIN_STRAIGHTNESS
        && m.sagitta_ratio <= SINGLE_DIAG_PATH_MAX_SAGITTA_RATIO
        && m.end_turn_deg <= SINGLE_DIAG_PATH_MAX_END_TURN_DEG
}

fn orthogonal_pair_to_diagonal(code: &str) -> u8 {
    match code {
        "U-R" | "R-U" => DIR_UP_RIGHT,
        "U-L" | "L-U" => DIR_UP_LEFT,
        "D-R" | "R-D" => DIR_DOWN_RIGHT,
        "D-L" | "L-D" => DIR_DOWN_LEFT,
        _ => DIR_NONE,
    }
}

fn should_preserve_two_seg_diagonal(diag_seg: &DirectionSegment, card_seg: &DirectionSegment) -> bool {
    if !diag_seg.has_geometry() || !card_seg.has_geometry() {
        return false;
    }
    let net_dx = diag_seg.dx + card_seg.dx;
    let net_dy = diag_seg.dy + card_seg.dy;
    let chord = net_dx.hypot(net_dy);
    let path_len = diag_seg.length + card_seg.length;
    if chord < 1.0 || path_len < 1.0 {
        return false;
    }
    if circular_delta_deg(segment_vector_angle_deg(net_dx, net_dy), direction_center_deg(diag_seg.dir))
        > SINGLE_DIAG_MAX_NET_ANGLE_ERR_DEG
    {
        return false;
    }
    let straightness = chord / path_len;
    let diag_share = diag_seg.length / path_len;
    if diag_seg.length >= card_seg.length * SINGLE_DIAG_TWO_SEG_DOMINANT_RATIO
        && straightness >= SINGLE_DIAG_TWO_SEG_MIN_STRAIGHTNESS
    {
        return true;
    }
    straightness >= SINGLE_DIAG_TWO_SEG_HIGH_STRAIGHTNESS && diag_share >= SINGLE_DIAG_MIN_DIAG_SHARE
}

fn should_preserve_triplet_diagonal(
    first_card: &DirectionSegment,
    mid_diag: &DirectionSegment,
    last_card: &DirectionSegment,
) -> bool {
    if !first_card.has_geometry() || !mid_diag.has_geometry() || !last_card.has_geometry() {
        return false;
    }
    let net_dx = first_card.dx + mid_diag.dx + last_card.dx;
    let net_dy = first_card.dy + mid_diag.dy + last_card.dy;
    let chord = net_dx.hypot(net_dy);
    let path_len = first_card.length + mid_diag.length + last_card.length;
    if chord < 1.0 || path_len < 1.0 {
        return false;
    }
    if circular_delta_deg(segment_vector_angle_deg(net_dx, net_dy), direction_center_deg(mid_diag.dir))
        > SINGLE_DIAG_MAX_NET_ANGLE_ERR_DEG
    {
        return false;
    }
    let straightness = chord / path_len;
    let diag_share = mid_diag.length / path_len;
    let max_arm = first_card.length.max(last_card.length);
    straightness >= SINGLE_DIAG_TRIPLET_MIN_STRAIGHTNESS
        && diag_share >= SINGLE_DIAG_MIN_DIAG_SHARE
        && mid_diag.length >= max_arm * SINGLE_DIAG_TRIPLET_DOMINANT_ARM_RATIO
}

#[inline]
fn merge_diag2(dir: u8, a: DirectionSegment, b: DirectionSegment) -> DirectionSegment {
    DirectionSegment::new(dir, a.length + b.length, a.dx + b.dx, a.dy + b.dy)
}

#[inline]
fn merge_diag3(dir: u8, a: DirectionSegment, b: DirectionSegment, c: DirectionSegment) -> DirectionSegment {
    DirectionSegment::new(dir, a.length + b.length + c.length, a.dx + b.dx + c.dx, a.dy + b.dy + c.dy)
}

#[inline]
fn sharp_diagonal_partner(cardinal: u8, diagonal: u8) -> u8 {
    match (cardinal, diagonal) {
        (DIR_DOWN, DIR_UP_RIGHT) => DIR_DOWN_RIGHT,
        (DIR_DOWN, DIR_UP_LEFT) => DIR_DOWN_LEFT,
        (DIR_UP, DIR_DOWN_RIGHT) => DIR_UP_RIGHT,
        (DIR_UP, DIR_DOWN_LEFT) => DIR_UP_LEFT,
        (DIR_RIGHT, DIR_DOWN_LEFT) => DIR_DOWN_RIGHT,
        (DIR_RIGHT, DIR_UP_LEFT) => DIR_UP_RIGHT,
        (DIR_LEFT, DIR_DOWN_RIGHT) => DIR_DOWN_LEFT,
        (DIR_LEFT, DIR_UP_RIGHT) => DIR_UP_LEFT,
        _ => DIR_NONE,
    }
}

fn tilt_toward_diagonal_deg(seg: &DirectionSegment, cardinal: u8, target_diag: u8) -> f64 {
    if seg.dx.hypot(seg.dy) < 1.0 {
        return 0.0;
    }
    let (primary, side) = match cardinal {
        DIR_DOWN => (
            seg.dy,
            if target_diag == DIR_DOWN_RIGHT {
                seg.dx
            } else if target_diag == DIR_DOWN_LEFT {
                -seg.dx
            } else {
                0.0
            },
        ),
        DIR_UP => (
            -seg.dy,
            if target_diag == DIR_UP_RIGHT {
                seg.dx
            } else if target_diag == DIR_UP_LEFT {
                -seg.dx
            } else {
                0.0
            },
        ),
        DIR_RIGHT => (
            seg.dx,
            if target_diag == DIR_DOWN_RIGHT {
                seg.dy
            } else if target_diag == DIR_UP_RIGHT {
                -seg.dy
            } else {
                0.0
            },
        ),
        DIR_LEFT => (
            -seg.dx,
            if target_diag == DIR_DOWN_LEFT {
                seg.dy
            } else if target_diag == DIR_UP_LEFT {
                -seg.dy
            } else {
                0.0
            },
        ),
        _ => return 0.0,
    };
    if primary <= 1e-6 || side <= 0.0 {
        return 0.0;
    }
    side.atan2(primary) * 180.0 / PI
}

fn compress_segments(segs: &mut Vec<DirectionSegment>) {
    let mut out: Vec<DirectionSegment> = Vec::with_capacity(segs.len());
    for s in segs.drain(..) {
        if s.dir == DIR_NONE || s.length <= 0.0 {
            continue;
        }
        if let Some(last) = out.last_mut() {
            if last.dir == s.dir {
                last.length += s.length;
                last.dx += s.dx;
                last.dy += s.dy;
                continue;
            }
        }
        out.push(s);
    }
    *segs = out;
}

fn resolve_sharp_diagonal_segments(current: &mut [DirectionSegment]) {
    if current.len() < 2 {
        return;
    }
    let mut changed = true;
    while changed {
        changed = false;
        for i in 0..(current.len() - 1) {
            let a_dir = current[i].dir;
            let b_dir = current[i + 1].dir;
            if !is_diagonal(a_dir) && is_diagonal(b_dir) {
                let partner = sharp_diagonal_partner(a_dir, b_dir);
                if partner != DIR_NONE
                    && tilt_toward_diagonal_deg(&current[i], a_dir, partner) >= SHARP_DIAG_PAIR_MIN_TILT_DEG
                {
                    current[i].dir = partner;
                    changed = true;
                }
            } else if is_diagonal(a_dir) && !is_diagonal(b_dir) {
                let partner = sharp_diagonal_partner(b_dir, a_dir);
                if partner != DIR_NONE
                    && tilt_toward_diagonal_deg(&current[i + 1], b_dir, partner) >= SHARP_DIAG_PAIR_MIN_TILT_DEG
                {
                    current[i + 1].dir = partner;
                    changed = true;
                }
            }
        }
    }

    if current.len() == 2 && opposite_cardinal(current[0].dir) == current[1].dir {
        let max_arm = current[0].length.max(current[1].length);
        let min_arm = current[0].length.min(current[1].length);
        let arms_balanced = (!current[0].has_geometry() && !current[1].has_geometry())
            || (max_arm > 1e-6 && min_arm >= max_arm * NARROW_CHEVRON_MIN_ARM_RATIO);
        if arms_balanced {
            let try_promote = |curr: &mut [DirectionSegment], diag0: u8, diag1: u8| -> bool {
                let t0 = tilt_toward_diagonal_deg(&curr[0], curr[0].dir, diag0);
                let t1 = tilt_toward_diagonal_deg(&curr[1], curr[1].dir, diag1);
                if t0 >= NARROW_CHEVRON_EACH_MIN_TILT_DEG
                    && t1 >= NARROW_CHEVRON_EACH_MIN_TILT_DEG
                    && (t0 + t1) >= NARROW_CHEVRON_TOTAL_SPREAD_DEG
                {
                    curr[0].dir = diag0;
                    curr[1].dir = diag1;
                    true
                } else {
                    false
                }
            };
            match current[0].dir {
                DIR_DOWN => {
                    if !try_promote(current, DIR_DOWN_RIGHT, DIR_UP_RIGHT) {
                        try_promote(current, DIR_DOWN_LEFT, DIR_UP_LEFT);
                    }
                }
                DIR_UP => {
                    if !try_promote(current, DIR_UP_RIGHT, DIR_DOWN_RIGHT) {
                        try_promote(current, DIR_UP_LEFT, DIR_DOWN_LEFT);
                    }
                }
                DIR_RIGHT => {
                    if !try_promote(current, DIR_DOWN_RIGHT, DIR_DOWN_LEFT) {
                        try_promote(current, DIR_UP_RIGHT, DIR_UP_LEFT);
                    }
                }
                DIR_LEFT => {
                    if !try_promote(current, DIR_DOWN_LEFT, DIR_DOWN_RIGHT) {
                        try_promote(current, DIR_UP_LEFT, DIR_UP_RIGHT);
                    }
                }
                _ => {}
            }
        }
    }
}

pub fn simplify_segments_detailed(
    mut current: Vec<DirectionSegment>,
    raw_pts: Option<&[TrackPoint]>,
    dpi_scale: f64,
    angle_tol_deg: f64,
    active_diag_mask: u8,
) -> Vec<DirectionSegment> {
    let s = clamp_dpi_scale(dpi_scale);
    compress_segments(&mut current);

    if current.len() >= 3 && current[0].has_geometry() && current[current.len() - 1].has_geometry() {
        if is_adjacent_45(current[0].dir, current[1].dir)
            && !is_diagonal(current[0].dir)
            && is_diagonal(current[1].dir)
        {
            let delta = circular_delta_deg(
                segment_angle_or_center_deg(&current[0]),
                segment_angle_or_center_deg(&current[1]),
            );
            if current[0].length <= (36.0 * s).max(current[1].length * SHORT_HEAD_SKEW_MAX_RATIO)
                && current[1].length >= 80.0 * s
                && delta <= 48.0
            {
                current[1] = merge_diag2(current[1].dir, current[0], current[1]);
                current.remove(0);
            }
        }
    }

    let mut modified = true;
    while modified && current.len() >= 3 {
        modified = false;
        let mut next: Vec<DirectionSegment> = Vec::with_capacity(current.len());
        let mut i = 0;
        while i < current.len() {
            if i + 3 < current.len() {
                let (a, d1, d2, c) = (current[i].dir, current[i + 1].dir, current[i + 2].dir, current[i + 3].dir);
                let shared = shared_cardinal_between_diagonals(d1, d2);
                let has_geom4 = current[i].has_geometry() && current[i + 3].has_geometry();
                let mid_not_huge = !has_geom4
                    || (current[i + 1].length + current[i + 2].length)
                        <= (260.0 * s).max((current[i].length + current[i + 3].length) * 2.2);
                if shared != DIR_NONE
                    && mid_not_huge
                    && is_corner_fillet(a, d1, shared)
                    && is_corner_fillet(shared, d2, c)
                {
                    next.push(current[i]);
                    next.push(merge_diag2(shared, current[i + 1], current[i + 2]));
                    next.push(current[i + 3]);
                    i += 4;
                    modified = true;
                    continue;
                }
            }
            if i + 3 < current.len() {
                let (a, b, c, d) = (current[i].dir, current[i + 1].dir, current[i + 2].dir, current[i + 3].dir);
                let opp_a = opposite_cardinal(a);
                if opp_a != DIR_NONE && c == opp_a && d != a && d != c {
                    let b_minor = (is_diagonal(b)
                        && (complete_incomplete_fillet(a, b).is_some()
                            || complete_incomplete_fillet(c, b).is_some()))
                        || (!is_diagonal(b) && b != a && b != c);
                    let arm_min = current[i].length.min(current[i + 2].length);
                    let d_len = current[i + 3].length;
                    let d_sub_ortho = !is_diagonal(d)
                        || (complete_incomplete_fillet(c, d).is_some() && d_len >= 22.0 * s);
                    if b_minor
                        && d_sub_ortho
                        && current[i + 1].length <= 36.0 * s
                        && current[i + 1].length < arm_min * 0.42
                        && current[i + 1].length < d_len * 0.50
                    {
                        next.push(current[i]);
                        next.push(current[i + 2]);
                        next.push(current[i + 3]);
                        i += 4;
                        modified = true;
                        continue;
                    }
                }
            }
            if i + 2 < current.len() {
                let (a, b, c) = (current[i].dir, current[i + 1].dir, current[i + 2].dir);
                let has_geom3 =
                    current[i].has_geometry() || current[i + 1].has_geometry() || current[i + 2].has_geometry();
                if is_jitter_rebound(&current[i], &current[i + 1], &current[i + 2], s) {
                    next.push(merge_diag3(a, current[i], current[i + 1], current[i + 2]));
                    i += 3;
                    modified = true;
                    continue;
                }
                if is_corner_fillet(a, b, c) {
                    let allow_single_diag = current.len() != 3 || path_allows_single_diagonal(raw_pts, b);
                    if allow_single_diag
                        && should_preserve_triplet_diagonal(&current[i], &current[i + 1], &current[i + 2])
                    {
                        next.push(merge_diag3(b, current[i], current[i + 1], current[i + 2]));
                        i += 3;
                        modified = true;
                        continue;
                    }
                    if has_geom3
                        && current[i + 1].length
                            > (110.0 * s).max((current[i].length + current[i + 2].length) * 0.68)
                    {
                        let min_side = current[i].length.min(current[i + 2].length);
                        if min_side <= 45.0 * s && min_side < current[i + 1].length * 0.25 {
                            if current[i].length <= current[i + 2].length {
                                next.push(merge_diag2(b, current[i], current[i + 1]));
                                next.push(current[i + 2]);
                            } else {
                                next.push(current[i]);
                                next.push(merge_diag2(b, current[i + 1], current[i + 2]));
                            }
                            i += 3;
                            modified = true;
                            continue;
                        }
                        next.push(current[i]);
                        i += 1;
                        continue;
                    }
                    next.push(current[i]);
                    next.push(current[i + 2]);
                    i += 3;
                    modified = true;
                    continue;
                }
                if is_diagonal_corner_fillet(a, b, c) {
                    let min_diag = current[i].length.min(current[i + 2].length);
                    let b_short = !has_geom3 || current[i + 1].length <= (60.0 * s).max(min_diag * 0.50);
                    if b_short {
                        next.push(current[i]);
                        next.push(current[i + 2]);
                        i += 3;
                        modified = true;
                        continue;
                    }
                }
                let opp_a = opposite_cardinal(a);
                let b_not_huge = !has_geom3
                    || current[i + 1].length
                        <= (120.0 * s).max((current[i].length + current[i + 2].length) * 0.90);
                if opp_a != DIR_NONE
                    && b_not_huge
                    && !is_diagonal(c)
                    && c != a
                    && c != opp_a
                    && is_diagonal(b)
                    && is_corner_fillet(opp_a, b, c)
                {
                    next.push(current[i]);
                    next.push(merge_diag2(c, current[i + 1], current[i + 2]));
                    i += 3;
                    modified = true;
                    continue;
                }
                if opp_a != DIR_NONE && c == opp_a {
                    let mid = complete_incomplete_fillet(a, b)
                        .or_else(|| complete_incomplete_fillet(c, b));
                    if let Some(m) = mid {
                        next.push(current[i]);
                        next.push(DirectionSegment::new(
                            m,
                            current[i + 1].length,
                            current[i + 1].dx,
                            current[i + 1].dy,
                        ));
                        next.push(current[i + 2]);
                        i += 3;
                        modified = true;
                        continue;
                    }
                }
                let shared_tail = shared_cardinal_between_diagonals(b, c);
                if shared_tail != DIR_NONE && is_corner_fillet(a, b, shared_tail) {
                    let tilt_a = tilt_toward_diagonal_deg(&current[i], a, b);
                    let is_arc_arm_bend = tilt_a >= ARC_ARM_DIAG_MERGE_MIN_TILT_DEG
                        || (tilt_a >= ARC_ARM_SHORT_BEND_MERGE_MIN_TILT_DEG
                            && current[i + 1].length < current[i + 2].length * ARC_ARM_SHORT_BEND_MAX_RATIO);
                    if is_arc_arm_bend {
                        next.push(merge_diag2(b, current[i], current[i + 1]));
                        next.push(current[i + 2]);
                        i += 3;
                        modified = true;
                        continue;
                    }
                    let b_not_huge_diag =
                        !has_geom3 || current[i + 1].length <= (150.0 * s).max(current[i].length * 1.6);
                    if b_not_huge_diag {
                        next.push(current[i]);
                        next.push(DirectionSegment::new(
                            shared_tail,
                            current[i + 1].length,
                            current[i + 1].dx,
                            current[i + 1].dy,
                        ));
                        next.push(current[i + 2]);
                        i += 3;
                        modified = true;
                        continue;
                    }
                }
            }
            next.push(current[i]);
            i += 1;
        }
        current = next;
        compress_segments(&mut current);
    }

    if current.len() >= 3 {
        let len = current.len();
        let prev = current[len - 2];
        let tail = current[len - 1];
        if prev.has_geometry()
            && tail.has_geometry()
            && is_diagonal(prev.dir)
            && !is_diagonal(tail.dir)
            && is_adjacent_45(prev.dir, tail.dir)
        {
            let delta = circular_delta_deg(
                segment_angle_or_center_deg(&prev),
                segment_angle_or_center_deg(&tail),
            );
            if delta < SHORT_TAIL_SKEW_MAX_DELTA_DEG
                && tail.length <= (85.0 * s).max(prev.length * SHORT_TAIL_SKEW_MAX_RATIO)
            {
                current[len - 2] = merge_diag2(prev.dir, prev, tail);
                current.pop();
            }
        }
    }

    let resolve_two_seg = |curr: &mut Vec<DirectionSegment>, diag_is_second: bool| -> bool {
        let seg0 = curr[0];
        let seg1 = curr[1];
        let card_seg = if diag_is_second { seg0 } else { seg1 };
        let diag_seg = if diag_is_second { seg1 } else { seg0 };
        let Some(completed) = complete_incomplete_fillet(card_seg.dir, diag_seg.dir) else {
            return false;
        };
        if !seg0.has_geometry() || !seg1.has_geometry() {
            if diag_is_second {
                curr[1].dir = completed;
            } else {
                curr[0].dir = completed;
            }
            return true;
        }
        let net_dx = seg0.dx + seg1.dx;
        let net_dy = seg0.dy + seg1.dy;
        let net_angle_deg = segment_vector_angle_deg(net_dx, net_dy);
        let seg_angle_delta = circular_delta_deg(
            segment_angle_or_center_deg(&seg0),
            segment_angle_or_center_deg(&seg1),
        );
        let path_metrics = raw_pts.map(compute_path_diagonal_metrics).unwrap_or_default();
        let corner_metrics = raw_pts
            .map(|p| analyze_polyline_corners(p, s))
            .unwrap_or_default();

        if path_allows_single_diagonal(raw_pts, diag_seg.dir)
            && should_preserve_two_seg_diagonal(&diag_seg, &card_seg)
        {
            curr[0] = merge_diag2(diag_seg.dir, seg0, seg1);
            curr.pop();
            return true;
        }
        let tiny_bend = seg_angle_delta < ADJ_TWO_SEG_COLLINEAR_MAX_DELTA_DEG;
        let short_tail_drift = diag_is_second
            && seg1.length < (24.0 * s).max(seg0.length * 0.18)
            && seg_angle_delta < 40.0;
        let mut blocked_strict = false;
        if has_diagonal(active_diag_mask, diag_seg.dir) && diag_is_second {
            let tail_err = circular_delta_deg(
                segment_angle_or_center_deg(&seg1),
                direction_center_deg(completed),
            );
            let has_real_corner = seg_angle_delta >= STRICT_DIAG_ORTHO_MIN_TURN_DELTA_DEG
                && (tail_err <= STRICT_DIAG_ORTHO_MAX_TARGET_ERR_DEG
                    || (path_metrics.valid && path_metrics.end_turn_deg >= STRICT_DIAG_ORTHO_MIN_END_TURN_DEG)
                    || corner_metrics.significant_corner_count > 0);
            if !has_real_corner {
                blocked_strict = true;
            }
        }
        if tiny_bend || short_tail_drift || blocked_strict {
            let single_dir = angle_deg_to_dir_with_hints(net_angle_deg, angle_tol_deg, active_diag_mask);
            let resolved_dir = if single_dir == card_seg.dir || single_dir == diag_seg.dir {
                single_dir
            } else if circular_delta_deg(net_angle_deg, direction_center_deg(diag_seg.dir))
                < circular_delta_deg(net_angle_deg, direction_center_deg(card_seg.dir))
            {
                diag_seg.dir
            } else {
                card_seg.dir
            };
            curr[0] = merge_diag2(resolved_dir, seg0, seg1);
            curr.pop();
            return true;
        }
        if diag_is_second {
            curr[1].dir = completed;
        } else if curr[0].length < curr[1].length * 0.40 {
            curr.remove(0);
        } else {
            curr[0].dir = completed;
        }
        true
    };

    let mut fillet_modified = true;
    while fillet_modified && current.len() >= 2 {
        fillet_modified = false;
        if current.len() == 2 {
            if complete_incomplete_fillet(current[0].dir, current[1].dir).is_some() {
                fillet_modified = resolve_two_seg(&mut current, true);
            } else if complete_incomplete_fillet(current[1].dir, current[0].dir).is_some() {
                fillet_modified = resolve_two_seg(&mut current, false);
            }
        } else {
            let len = current.len();
            if let Some(completed) = complete_incomplete_fillet(current[len - 2].dir, current[len - 1].dir) {
                let prev_prev = current[len - 3].dir;
                let opp_prev_prev = opposite_cardinal(prev_prev);
                let has_geom_back = current[len - 1].has_geometry();
                if opp_prev_prev != DIR_NONE && completed == opp_prev_prev {
                    if !has_geom_back || current[len - 1].length >= 16.0 * s {
                        current[len - 1].dir = completed;
                    } else {
                        current.pop();
                    }
                    fillet_modified = true;
                } else if completed == prev_prev {
                    let is_short_droop = !has_geom_back
                        || current[len - 1].length <= (95.0 * s).max(current[len - 2].length * 0.75);
                    if is_short_droop {
                        current.pop();
                        fillet_modified = true;
                    }
                } else if opp_prev_prev != DIR_NONE
                    && current[len - 2].dir == opp_prev_prev
                    && current[len - 1].length >= 22.0 * s
                    && current[len - 1].length >= current[len - 2].length * 0.25
                {
                    current[len - 1].dir = completed;
                    fillet_modified = true;
                } else if current[len - 1].length >= 24.0 * s
                    && current[len - 1].length >= current[len - 2].length * 0.45
                {
                    current[len - 1].dir = completed;
                    fillet_modified = true;
                } else {
                    current.pop();
                    fillet_modified = true;
                }
            }
        }
        if current.len() >= 3 {
            if let Some(invented) = complete_incomplete_fillet(current[1].dir, current[0].dir) {
                let is_rev3 = opposite_cardinal(current[2].dir) != DIR_NONE
                    && invented == opposite_cardinal(current[2].dir);
                let drop_ratio = if is_rev3 { 0.22 } else { 0.40 };
                if current[0].length < current[1].length * drop_ratio {
                    current.remove(0);
                } else {
                    current[0].dir = invented;
                }
                fillet_modified = true;
            } else if current.len() == 3
                && is_diagonal(current[0].dir)
                && !is_diagonal(current[1].dir)
                && !is_diagonal(current[2].dir)
            {
                let opp_second = opposite_cardinal(current[1].dir);
                let err_to_opp = circular_delta_deg(
                    segment_angle_or_center_deg(&current[0]),
                    direction_center_deg(opp_second),
                );
                let allow_norm = !current[0].has_geometry()
                    || err_to_opp <= 38.0
                    || current[0].length <= current[1].length * 1.4;
                if opp_second != DIR_NONE
                    && allow_norm
                    && is_corner_fillet(opp_second, current[0].dir, current[2].dir)
                {
                    current[0].dir = opp_second;
                    fillet_modified = true;
                }
            }
        }
        compress_segments(&mut current);
    }

    resolve_sharp_diagonal_segments(&mut current);
    compress_segments(&mut current);
    current
}

#[inline]
fn pt_dist(a: ShapeSamplePoint, b: ShapeSamplePoint) -> f64 {
    (b.x - a.x).hypot(b.y - a.y)
}

fn polyline_length(pts: &[ShapeSamplePoint]) -> f64 {
    pts.windows(2).map(|w| pt_dist(w[0], w[1])).sum()
}

fn resample_and_normalize(raw: &[ShapeSamplePoint], out: &mut [ShapeSamplePoint; SHAPE_SAMPLE_COUNT]) -> bool {
    if raw.len() < 2 {
        return false;
    }
    let total_len = polyline_length(raw);
    if total_len < 1e-4 {
        return false;
    }
    let step = total_len / (SHAPE_SAMPLE_COUNT - 1) as f64;
    out[0] = raw[0];
    let mut out_idx = 1;
    let mut accum = 0.0;
    let mut prev = raw[0];
    for &curr in &raw[1..] {
        if out_idx >= SHAPE_SAMPLE_COUNT {
            break;
        }
        let mut seg_len = pt_dist(prev, curr);
        while seg_len > 1e-9 && accum + seg_len >= step && out_idx < SHAPE_SAMPLE_COUNT {
            let t = (step - accum) / seg_len;
            let interp = ShapeSamplePoint {
                x: prev.x + (curr.x - prev.x) * t,
                y: prev.y + (curr.y - prev.y) * t,
            };
            out[out_idx] = interp;
            out_idx += 1;
            prev = interp;
            seg_len = pt_dist(prev, curr);
            accum = 0.0;
        }
        accum += seg_len;
        prev = curr;
    }
    let back = raw[raw.len() - 1];
    while out_idx < SHAPE_SAMPLE_COUNT {
        out[out_idx] = back;
        out_idx += 1;
    }
    let cx = out.iter().map(|p| p.x).sum::<f64>() / SHAPE_SAMPLE_COUNT as f64;
    let cy = out.iter().map(|p| p.y).sum::<f64>() / SHAPE_SAMPLE_COUNT as f64;
    let mut sq_sum = 0.0;
    for p in out.iter_mut() {
        p.x -= cx;
        p.y -= cy;
        sq_sum += p.x * p.x + p.y * p.y;
    }
    let rms = (sq_sum / SHAPE_SAMPLE_COUNT as f64).sqrt();
    if rms < 1e-4 {
        return false;
    }
    for p in out.iter_mut() {
        p.x /= rms;
        p.y /= rms;
    }
    true
}

fn resample_track_points_and_normalize(
    raw: &[TrackPoint],
    out: &mut [ShapeSamplePoint; SHAPE_SAMPLE_COUNT],
) -> Option<(f64, f64)> {
    if raw.len() < 2 {
        return None;
    }
    let pts: Vec<ShapeSamplePoint> = raw
        .iter()
        .map(|p| ShapeSamplePoint { x: p.x as f64, y: p.y as f64 })
        .collect();
    let total_len = polyline_length(&pts);
    if total_len < 1e-4 {
        return None;
    }
    let chord = pt_dist(pts[0], pts[pts.len() - 1]);
    if !resample_and_normalize(&pts, out) {
        return None;
    }
    Some((total_len, chord / total_len))
}

fn direction_unit_vector_screen(d: u8) -> ShapeSamplePoint {
    const INV_SQRT2: f64 = 0.7071067811865475244;
    match d {
        DIR_RIGHT => ShapeSamplePoint { x: 1.0, y: 0.0 },
        DIR_LEFT => ShapeSamplePoint { x: -1.0, y: 0.0 },
        DIR_UP => ShapeSamplePoint { x: 0.0, y: -1.0 },
        DIR_DOWN => ShapeSamplePoint { x: 0.0, y: 1.0 },
        DIR_UP_RIGHT => ShapeSamplePoint { x: INV_SQRT2, y: -INV_SQRT2 },
        DIR_UP_LEFT => ShapeSamplePoint { x: -INV_SQRT2, y: -INV_SQRT2 },
        DIR_DOWN_RIGHT => ShapeSamplePoint { x: INV_SQRT2, y: INV_SQRT2 },
        DIR_DOWN_LEFT => ShapeSamplePoint { x: -INV_SQRT2, y: INV_SQRT2 },
        _ => ShapeSamplePoint { x: 0.0, y: 0.0 },
    }
}

fn chaikin_smooth(mut pts: Vec<ShapeSamplePoint>, iterations: usize) -> Vec<ShapeSamplePoint> {
    for _ in 0..iterations {
        if pts.len() < 3 {
            break;
        }
        let mut next = Vec::with_capacity(pts.len() * 2);
        next.push(pts[0]);
        for w in pts.windows(2) {
            next.push(ShapeSamplePoint {
                x: 0.75 * w[0].x + 0.25 * w[1].x,
                y: 0.75 * w[0].y + 0.25 * w[1].y,
            });
            next.push(ShapeSamplePoint {
                x: 0.25 * w[0].x + 0.75 * w[1].x,
                y: 0.25 * w[0].y + 0.75 * w[1].y,
            });
        }
        next.push(pts[pts.len() - 1]);
        pts = next;
    }
    pts
}

fn score_normalized_shapes(
    u: &[ShapeSamplePoint; SHAPE_SAMPLE_COUNT],
    t: &[ShapeSamplePoint; SHAPE_SAMPLE_COUNT],
) -> f64 {
    let mut dist_sum = 0.0;
    let mut max_dist = 0.0_f64;
    for i in 0..SHAPE_SAMPLE_COUNT {
        let d = pt_dist(u[i], t[i]);
        dist_sum += d;
        if d > max_dist {
            max_dist = d;
        }
    }
    let pos_score = (1.0 - (dist_sum / SHAPE_SAMPLE_COUNT as f64) / 1.45).clamp(0.0, 1.0);

    let mut cos_sum = 0.0;
    let mut valid_tangents = 0;
    let mut tail_cos_sum = 0.0;
    let mut tail_tangents = 0;
    let tail_start = (SHAPE_SAMPLE_COUNT * 2) / 3;
    for i in 0..(SHAPE_SAMPLE_COUNT - 1) {
        let ux = u[i + 1].x - u[i].x;
        let uy = u[i + 1].y - u[i].y;
        let tx = t[i + 1].x - t[i].x;
        let ty = t[i + 1].y - t[i].y;
        let ul = ux.hypot(uy);
        let tl = tx.hypot(ty);
        if ul > 1e-6 && tl > 1e-6 {
            let c = (ux * tx + uy * ty) / (ul * tl);
            cos_sum += c;
            valid_tangents += 1;
            if i >= tail_start {
                tail_cos_sum += c;
                tail_tangents += 1;
            }
        }
    }
    let dir_score = if valid_tangents > 0 {
        (cos_sum / valid_tangents as f64).clamp(0.0, 1.0)
    } else {
        0.0
    };
    let endpoint_cos = |a: usize, b: usize| -> f64 {
        let ux = u[b].x - u[a].x;
        let uy = u[b].y - u[a].y;
        let tx = t[b].x - t[a].x;
        let ty = t[b].y - t[a].y;
        let ul = ux.hypot(uy);
        let tl = tx.hypot(ty);
        if ul <= 1e-6 || tl <= 1e-6 {
            0.0
        } else {
            ((ux * tx + uy * ty) / (ul * tl)).clamp(0.0, 1.0)
        }
    };
    let endpoint_score = 0.5 * (endpoint_cos(0, 3) + endpoint_cos(SHAPE_SAMPLE_COUNT - 4, SHAPE_SAMPLE_COUNT - 1));
    let mut score = (0.44 * pos_score + 0.36 * dir_score + 0.20 * endpoint_score) * 100.0;
    if max_dist > 1.25 {
        score *= (1.0 - (max_dist - 1.25) * 0.28).clamp(0.55, 1.0);
    }
    if tail_tangents >= 3 {
        let tail_avg = tail_cos_sum / tail_tangents as f64;
        if tail_avg < 0.15 {
            score *= (0.68 + tail_avg * 0.80).clamp(0.50, 0.88);
        }
    }
    score
}

#[derive(Default)]
struct PathTopologyMetrics {
    total_abs_turn_deg: f64,
    significant_turns: usize,
    tail_abs_turn_deg: f64,
    tail_path_len: f64,
    tail_bbox_diag: f64,
    coarse_count: usize,
}

fn compute_path_topology_metrics(raw: &[TrackPoint], step_min_px: f64, dpi_scale: f64) -> PathTopologyMetrics {
    let mut m = PathTopologyMetrics::default();
    if raw.len() < 3 {
        return m;
    }
    let s = clamp_dpi_scale(dpi_scale);
    let eff_step = (step_min_px * s).max(4.0);
    let mut coarse = Vec::with_capacity(raw.len());
    coarse.push(raw[0]);
    for &p in &raw[1..] {
        let last = coarse[coarse.len() - 1];
        if ((p.x - last.x) as f64).hypot((p.y - last.y) as f64) >= eff_step {
            coarse.push(p);
        }
    }
    let back = raw[raw.len() - 1];
    let clast = coarse[coarse.len() - 1];
    if (clast.x != back.x || clast.y != back.y)
        && ((back.x - clast.x) as f64).hypot((back.y - clast.y) as f64) >= eff_step * 0.5
    {
        coarse.push(back);
    }
    m.coarse_count = coarse.len();
    if coarse.len() < 3 {
        return m;
    }
    let mut seg_lens = Vec::with_capacity(coarse.len() - 1);
    let mut seg_angles = Vec::with_capacity(coarse.len() - 1);
    for w in coarse.windows(2) {
        let dx = (w[1].x - w[0].x) as f64;
        let dy = (w[1].y - w[0].y) as f64;
        let len = dx.hypot(dy);
        if len >= 1.0 {
            seg_lens.push(len);
            seg_angles.push(segment_vector_angle_deg(dx, dy));
        }
    }
    if seg_angles.len() < 2 {
        return m;
    }
    let mut accum = 0.0;
    for i in 1..seg_angles.len() {
        let turn = circular_delta_deg(seg_angles[i - 1], seg_angles[i]);
        m.total_abs_turn_deg += turn;
        accum += turn;
        if accum >= 60.0 {
            m.significant_turns += 1;
            accum = 0.0;
        }
    }
    let mut tail_len = 0.0;
    let max_tail = 420.0 * s;
    let mut tail_start = seg_lens.len() - 1;
    while tail_start > 0 && tail_len < max_tail {
        tail_len += seg_lens[tail_start];
        tail_start -= 1;
    }
    tail_len += seg_lens[tail_start];
    let mut tail_turn = 0.0;
    for i in (tail_start + 1)..seg_angles.len() {
        tail_turn += circular_delta_deg(seg_angles[i - 1], seg_angles[i]);
    }
    let (mut min_x, mut max_x) = (coarse[tail_start].x, coarse[tail_start].x);
    let (mut min_y, mut max_y) = (coarse[tail_start].y, coarse[tail_start].y);
    for p in &coarse[(tail_start + 1)..] {
        min_x = min_x.min(p.x);
        max_x = max_x.max(p.x);
        min_y = min_y.min(p.y);
        max_y = max_y.max(p.y);
    }
    m.tail_abs_turn_deg = tail_turn;
    m.tail_path_len = tail_len;
    m.tail_bbox_diag = ((max_x - min_x) as f64).hypot((max_y - min_y) as f64);
    m
}

pub fn compile_single_shape_template(bare_dir: &str) -> CompiledTemplateInfo {
    let mut tpl = CompiledTemplateInfo::default();
    let dirs = code_to_directions(bare_dir);
    tpl.segment_count = dirs.len();
    if dirs.is_empty() {
        return tpl;
    }
    let mut abs_turn = 0.0;
    for w in dirs.windows(2) {
        abs_turn += circular_delta_deg(direction_center_deg(w[0]), direction_center_deg(w[1]));
    }
    tpl.template_abs_turn_deg = abs_turn;

    let push_proto = |tpl: &mut CompiledTemplateInfo, weights: &[f64], allow_arc: bool| {
        if tpl.prototype_count >= tpl.prototypes.len() {
            return;
        }
        let mut poly = Vec::with_capacity(dirs.len() + 1);
        poly.push(ShapeSamplePoint { x: 0.0, y: 0.0 });
        for (i, &d) in dirs.iter().enumerate() {
            let w = weights.get(i).copied().unwrap_or(1.0);
            let v = direction_unit_vector_screen(d);
            let last = poly[poly.len() - 1];
            poly.push(ShapeSamplePoint { x: last.x + v.x * w, y: last.y + v.y * w });
        }
        let tlen = polyline_length(&poly);
        let mut proto = CompiledShapePrototype::default();
        proto.template_straightness = if tlen > 1e-4 {
            pt_dist(poly[0], poly[poly.len() - 1]) / tlen
        } else {
            1.0
        };
        if !resample_and_normalize(&poly, &mut proto.norm_poly) {
            return;
        }
        proto.has_poly = 1;
        if allow_arc && dirs.len() >= 2 && resample_and_normalize(&chaikin_smooth(poly, 3), &mut proto.norm_arc) {
            proto.has_arc = 1;
        }
        tpl.prototypes[tpl.prototype_count] = proto;
        tpl.prototype_count += 1;
    };

    let eq_w = vec![1.0; dirs.len()];
    push_proto(&mut tpl, &eq_w, true);
    if dirs.len() == 2 {
        push_proto(&mut tpl, &[1.0, 0.45], false);
        push_proto(&mut tpl, &[0.45, 1.0], false);
    }
    if dirs.len() == 3
        && opposite_cardinal(dirs[0]) != DIR_NONE
        && dirs[1] == opposite_cardinal(dirs[0])
        && dirs[2] != dirs[0]
        && dirs[2] != dirs[1]
    {
        push_proto(&mut tpl, &[1.0, 0.5, 1.0], false);
    }
    tpl
}

fn score_compiled_template(
    norm_user: &[ShapeSamplePoint; SHAPE_SAMPLE_COUNT],
    user_straightness: f64,
    tpl: &CompiledTemplateInfo,
) -> i32 {
    if tpl.prototype_count == 0 || tpl.segment_count == 0 {
        return 0;
    }
    let mut best = 0.0_f64;
    for i in 0..tpl.prototype_count {
        let proto = &tpl.prototypes[i];
        if proto.has_poly == 0 {
            continue;
        }
        let mut score = score_normalized_shapes(norm_user, &proto.norm_poly);
        if proto.has_arc != 0 {
            score = score.max(score_normalized_shapes(norm_user, &proto.norm_arc));
        }
        if tpl.segment_count == 1 && user_straightness < 0.72 {
            score *= 0.72;
        } else if tpl.segment_count >= 2 && proto.template_straightness < 0.88 && user_straightness > 0.95 {
            score *= 0.72;
        }
        if score > best {
            best = score;
        }
    }
    best.round().clamp(0.0, 100.0) as i32
}

pub fn compute_shape_similarity(pts: &[TrackPoint], bare_dir: &str) -> i32 {
    if pts.len() < 2 || bare_dir.is_empty() {
        return 0;
    }
    let mut norm = [ShapeSamplePoint::default(); SHAPE_SAMPLE_COUNT];
    let Some((total_len, straightness)) = resample_track_points_and_normalize(pts, &mut norm) else {
        return 0;
    };
    if total_len < 12.0 {
        return 0;
    }
    let tpl = compile_single_shape_template(bare_dir);
    score_compiled_template(&norm, straightness, &tpl)
}

pub fn match_compiled_shapes(
    pts: &[TrackPoint],
    infos: &[CompiledTemplateInfo],
    bare_dirs: &[&str],
    threshold_percent: i32,
    min_seg_dist: i32,
    dpi_scale: f64,
) -> (bool, ShapeMatchDiag) {
    let mut diag = ShapeMatchDiag::default();
    let threshold = threshold_percent.clamp(50, 100);
    if threshold >= 100 || pts.len() < 2 || infos.is_empty() {
        return (false, diag);
    }
    let s = clamp_dpi_scale(dpi_scale);
    let mut norm = [ShapeSamplePoint::default(); SHAPE_SAMPLE_COUNT];
    let Some((total_len, straightness)) = resample_track_points_and_normalize(pts, &mut norm) else {
        return (false, diag);
    };
    let min_req = compute_scaled_min_segment_px(min_seg_dist, s).max(12.0 * s);
    if total_len < min_req {
        return (false, diag);
    }
    let topo = compute_path_topology_metrics(pts, 12.0, s);
    let mut best_score = -1;
    let mut second_score = -1;
    let mut best_idx: i32 = -1;
    let mut second_idx: i32 = -1;

    for (idx, tpl) in infos.iter().enumerate() {
        if tpl.segment_count <= 1 || tpl.prototype_count == 0 {
            continue;
        }
        if topo.total_abs_turn_deg > tpl.template_abs_turn_deg + 210.0 {
            continue;
        }
        if topo.significant_turns > tpl.segment_count + 2 {
            continue;
        }
        let score = score_compiled_template(&norm, straightness, tpl);
        let cur_bare = bare_dirs.get(idx).copied().unwrap_or("");
        let best_bare = if best_idx >= 0 {
            bare_dirs.get(best_idx as usize).copied().unwrap_or("")
        } else {
            ""
        };
        if score > best_score {
            if best_idx >= 0 && cur_bare != best_bare {
                second_score = best_score;
                second_idx = best_idx;
            }
            best_score = score;
            best_idx = idx as i32;
        } else if (best_idx < 0 || cur_bare != best_bare) && score > second_score {
            second_score = score;
            second_idx = idx as i32;
        }
    }
    diag.top1_index = best_idx;
    diag.top1_percent = best_score.max(0);
    diag.top2_index = second_idx;
    diag.top2_percent = second_score.max(0);
    if best_idx < 0 || best_score < threshold {
        return (false, diag);
    }
    if second_score >= threshold && (best_score - second_score) < 2 && best_score < threshold + 4 {
        diag.rejected_by_ambiguity = 1;
        return (false, diag);
    }
    (true, diag)
}

fn collapse_shallow_diagonal_arc(
    code: &str,
    pts: &[TrackPoint],
    min_seg_dist: i32,
    dpi_scale: f64,
    active_diag_mask: u8,
) -> String {
    let target_diag = orthogonal_pair_to_diagonal(code);
    if target_diag == DIR_NONE || pts.len() < 4 {
        return code.to_string();
    }
    let s = clamp_dpi_scale(dpi_scale);
    let m = compute_path_diagonal_metrics(pts);
    let min_req = compute_scaled_min_segment_px(min_seg_dist, s).max(24.0 * s);
    if !m.valid || m.chord < min_req || m.total_len < min_req {
        return code.to_string();
    }
    let has_t = has_diagonal(active_diag_mask, target_diag);
    let max_err = if has_t { 19.0 } else { SHALLOW_ARC_MAX_NET_ANGLE_ERR_DEG };
    let min_straight = if has_t { 0.935 } else { SHALLOW_ARC_MIN_STRAIGHTNESS };
    let max_sagitta = if has_t { 0.145 } else { SHALLOW_ARC_MAX_SAGITTA_RATIO };
    let max_end_turn = if has_t { 45.0 } else { SHALLOW_ARC_MAX_END_TURN_DEG };
    if circular_delta_deg(m.net_angle_deg, direction_center_deg(target_diag)) > max_err
        || m.straightness < min_straight
        || m.sagitta_ratio > max_sagitta
        || m.end_turn_deg > max_end_turn
    {
        return code.to_string();
    }
    dir_to_code(target_diag).to_string()
}

pub fn refine_code_with_path(
    code: &str,
    pts: &[TrackPoint],
    min_seg_dist: i32,
    dpi_scale: f64,
    active_diag_mask: u8,
) -> String {
    if code.is_empty() || pts.len() < 3 {
        return code.to_string();
    }
    if orthogonal_pair_to_diagonal(code) != DIR_NONE {
        return collapse_shallow_diagonal_arc(code, pts, min_seg_dist, dpi_scale, active_diag_mask);
    }
    if code.contains('-') || !matches!(code, "U" | "D" | "L" | "R") {
        return code.to_string();
    }
    let s = clamp_dpi_scale(dpi_scale);
    let min_seg = compute_scaled_min_segment_px(min_seg_dist, s).round() as i32;
    let turn_seg = min_seg.min((MAX_TURN_SEGMENT_DISTANCE_PX as f64 * s).round() as i32);
    let user_turn_floor = if min_seg_dist > 32 {
        (min_seg as f64 * 0.55).round() as i32
    } else {
        turn_seg + (4.0 * s).round() as i32
    };
    let strict_diag = active_diag_mask != 0;
    let (sx, sy) = (pts[0].x, pts[0].y);
    let (ex, ey) = (pts[pts.len() - 1].x, pts[pts.len() - 1].y);

    let mut best_score = -1;
    let mut best_second_ortho = 0;
    let mut consider = |fp: i32, fo: i32, sp: i32, so: i32| {
        if fp < (turn_seg * 2).max(min_seg) {
            return;
        }
        let sec_len = so.abs();
        let base_floor = if strict_diag { user_turn_floor.max(min_seg) } else { user_turn_floor };
        let req_len = base_floor.max(fp * 16 / 100);
        if sec_len < req_len {
            return;
        }
        if fo.abs() * 2 > fp {
            return;
        }
        if strict_diag {
            if sec_len * 2 < sp.abs() * 5 {
                return;
            }
        } else if sec_len * 4 < sp.abs() * 5 {
            return;
        }
        let score = fp + sec_len - fo.abs() - sp.abs();
        if score > best_score {
            best_score = score;
            best_second_ortho = so;
        }
    };

    if code == "D" || code == "U" {
        for p in &pts[1..pts.len() - 1] {
            let fp = if code == "D" { p.y - sy } else { sy - p.y };
            let fo = p.x - sx;
            let sp = if code == "D" { ey - p.y } else { p.y - ey };
            let so = ex - p.x;
            consider(fp, fo, sp, so);
        }
        if best_score >= 0 {
            return format!("{}-{}", code, if best_second_ortho >= 0 { "R" } else { "L" });
        }
    } else {
        for p in &pts[1..pts.len() - 1] {
            let fp = if code == "R" { p.x - sx } else { sx - p.x };
            let fo = p.y - sy;
            let sp = if code == "R" { ex - p.x } else { p.x - ex };
            let so = ey - p.y;
            consider(fp, fo, sp, so);
        }
        if best_score >= 0 {
            return format!("{}-{}", code, if best_second_ortho >= 0 { "D" } else { "U" });
        }
    }
    code.to_string()
}

pub fn is_scribble_canceled(dirs: &[u8], pts: &[TrackPoint], dpi_scale: f64) -> bool {
    if pts.len() < 6 {
        return false;
    }
    let s = clamp_dpi_scale(dpi_scale);
    let mut total_dist = 0.0;
    let (mut min_x, mut max_x) = (pts[0].x, pts[0].x);
    let (mut min_y, mut max_y) = (pts[0].y, pts[0].y);
    for w in pts.windows(2) {
        total_dist += ((w[1].x - w[0].x) as f64).hypot((w[1].y - w[0].y) as f64);
        min_x = min_x.min(w[1].x);
        max_x = max_x.max(w[1].x);
        min_y = min_y.min(w[1].y);
        max_y = max_y.max(w[1].y);
    }
    let bbox_diag = ((max_x - min_x) as f64).hypot((max_y - min_y) as f64);
    let mut reversals = 0;
    if dirs.len() >= 3 {
        for i in 2..dirs.len() {
            if dirs[i - 2] == dirs[i]
                && dirs[i - 2] != dirs[i - 1]
                && circular_delta_deg(direction_center_deg(dirs[i - 2]), direction_center_deg(dirs[i - 1])) >= 135.0
            {
                reversals += 1;
            }
        }
    }
    let topo = compute_path_topology_metrics(pts, 10.0, s);
    if reversals >= 3 {
        return true;
    }
    if total_dist > 100.0 * s && bbox_diag < 50.0 * s && reversals >= 2 {
        return true;
    }
    if topo.coarse_count >= 10 && topo.total_abs_turn_deg >= 600.0 {
        return true;
    }
    if topo.tail_path_len >= 160.0 * s
        && topo.tail_abs_turn_deg >= 420.0
        && (topo.tail_bbox_diag < 1.0 || (topo.tail_path_len / topo.tail_bbox_diag) >= 2.8)
    {
        return true;
    }
    false
}
