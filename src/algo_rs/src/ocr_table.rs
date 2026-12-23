#![forbid(unsafe_code)]
//! Pure OCR table grid detection, 1D vertical corridor stitching, column merging,
//! HTML escaping, TSV export, and Windows `CF_HTML` clipboard payload builder.

const MIN_TABLE_ROWS: usize = 2;
const MIN_TABLE_COLS: usize = 2;
const MIN_MULTI_COL_ROWS: usize = 2;

#[derive(Clone, Debug)]
pub struct CellToken {
    pub text: String,
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

impl CellToken {
    #[inline]
    fn left(&self) -> f32 {
        self.x as f32
    }
    #[inline]
    fn right(&self) -> f32 {
        (self.x + self.w.max(1)) as f32
    }
    #[inline]
    fn cx(&self) -> f32 {
        self.x as f32 + (self.w.max(1) as f32) * 0.5
    }
    #[inline]
    fn cy(&self) -> f32 {
        self.y as f32 + (self.h.max(1) as f32) * 0.5
    }
    #[inline]
    fn height(&self) -> f32 {
        self.h.max(1) as f32
    }
}

#[derive(Clone, Debug, Default)]
pub struct TableGrid {
    pub is_table: bool,
    pub row_count: usize,
    pub col_count: usize,
    pub cells: Vec<Vec<String>>,
}

pub fn trim_ascii_whitespace(sv: &str) -> &str {
    sv.trim_matches(|c| matches!(c, ' ' | '\t' | '\r' | '\n'))
}

pub fn sanitize_tsv_cell(sv: &str) -> String {
    let mut out = String::with_capacity(sv.len());
    for ch in sv.chars() {
        if matches!(ch, '\t' | '\r' | '\n') {
            if !out.is_empty() && !out.ends_with(' ') {
                out.push(' ');
            }
        } else {
            out.push(ch);
        }
    }
    let mut s = trim_ascii_whitespace(&out).to_string();
    let bytes = s.as_bytes();
    if bytes.len() >= 3
        && bytes[bytes.len() - 2] == b' '
        && matches!(bytes[bytes.len() - 1], b',' | b'.' | b'|' | b'_')
    {
        s.truncate(bytes.len() - 2);
        s = trim_ascii_whitespace(&s).to_string();
    }
    s
}

pub fn is_pure_separator_noise_token(sv: &str) -> bool {
    if sv.is_empty() {
        return true;
    }
    let b = sv.as_bytes();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if matches!(
            c,
            b' ' | b'\t' | b',' | b'.' | b'-' | b'_' | b'|' | b':' | b';' | b'\'' | b'`'
        ) {
            i += 1;
            continue;
        }
        if c == 0xC2 && i + 1 < b.len() && b[i + 1] == 0xB7 {
            i += 2;
            continue;
        }
        if c == 0xE3 && i + 2 < b.len() && b[i + 1] == 0x80 && (b[i + 2] == 0x81 || b[i + 2] == 0x82) {
            i += 3;
            continue;
        }
        return false;
    }
    true
}

pub fn escape_html(text: &str) -> String {
    let mut out = String::with_capacity(text.len() + 16);
    for ch in text.chars() {
        match ch {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&#39;"),
            _ => out.push(ch),
        }
    }
    out
}

pub fn build_cf_html_clipboard_payload(html_fragment: &str) -> String {
    const DOC_PREFIX: &str = "<html>\r\n<body>\r\n<!--StartFragment-->";
    const DOC_SUFFIX: &str = "<!--EndFragment-->\r\n</body>\r\n</html>";
    let header_len = format!(
        "Version:0.9\r\nStartHTML:{:010}\r\nEndHTML:{:010}\r\nStartFragment:{:010}\r\nEndFragment:{:010}\r\n",
        0, 0, 0, 0
    )
    .len();
    let start_html = header_len;
    let start_fragment = start_html + DOC_PREFIX.len();
    let end_fragment = start_fragment + html_fragment.len();
    let end_html = end_fragment + DOC_SUFFIX.len();
    let header = format!(
        "Version:0.9\r\nStartHTML:{:010}\r\nEndHTML:{:010}\r\nStartFragment:{:010}\r\nEndFragment:{:010}\r\n",
        start_html, end_html, start_fragment, end_fragment
    );
    let mut payload = String::with_capacity(end_html + 4);
    payload.push_str(&header);
    payload.push_str(DOC_PREFIX);
    payload.push_str(html_fragment);
    payload.push_str(DOC_SUFFIX);
    payload
}

struct VisualRow {
    cells: Vec<CellToken>,
    sum_cy: f32,
    sum_h: f32,
}

impl VisualRow {
    fn avg_cy(&self) -> f32 {
        if self.cells.is_empty() {
            0.0
        } else {
            self.sum_cy / self.cells.len() as f32
        }
    }
    fn avg_h(&self) -> f32 {
        if self.cells.is_empty() {
            16.0
        } else {
            self.sum_h / self.cells.len() as f32
        }
    }
}

#[derive(Clone, Copy)]
struct ColumnCluster {
    min_left: f32,
    max_right: f32,
    sum_left: f32,
    sum_center: f32,
    sum_right: f32,
    count: usize,
}

impl ColumnCluster {
    fn new() -> Self {
        Self {
            min_left: 0.0,
            max_right: 0.0,
            sum_left: 0.0,
            sum_center: 0.0,
            sum_right: 0.0,
            count: 0,
        }
    }
    fn avg_left(&self) -> f32 {
        if self.count > 0 { self.sum_left / self.count as f32 } else { self.min_left }
    }
    fn avg_center(&self) -> f32 {
        if self.count > 0 { self.sum_center / self.count as f32 } else { (self.min_left + self.max_right) * 0.5 }
    }
    fn avg_right(&self) -> f32 {
        if self.count > 0 { self.sum_right / self.count as f32 } else { self.max_right }
    }
    fn absorb(&mut self, tok: &CellToken) {
        if self.count == 0 {
            self.min_left = tok.left();
            self.max_right = tok.right();
        } else {
            self.min_left = self.min_left.min(tok.left());
            self.max_right = self.max_right.max(tok.right());
        }
        self.sum_left += tok.left();
        self.sum_center += tok.cx();
        self.sum_right += tok.right();
        self.count += 1;
    }
    fn merge_from(&mut self, other: &ColumnCluster) {
        if other.count == 0 {
            return;
        }
        if self.count == 0 {
            *self = *other;
            return;
        }
        self.min_left = self.min_left.min(other.min_left);
        self.max_right = self.max_right.max(other.max_right);
        self.sum_left += other.sum_left;
        self.sum_center += other.sum_center;
        self.sum_right += other.sum_right;
        self.count += other.count;
    }
}

fn horizontal_match_cost(tok: &CellToken, col: &ColumnCluster, med_h: f32) -> f32 {
    let overlap_left = tok.left().max(col.min_left);
    let overlap_right = tok.right().min(col.max_right);
    let overlap = overlap_right - overlap_left;
    let min_span = (tok.right() - tok.left()).min(col.max_right - col.min_left).max(1.0);

    let left_diff = (tok.left() - col.avg_left()).abs();
    let center_diff = (tok.cx() - col.avg_center()).abs();
    let right_diff = (tok.right() - col.avg_right()).abs();
    let min_align = left_diff.min(center_diff).min(right_diff);

    if overlap > min_span * 0.20 {
        return min_align * 0.45;
    }
    if min_align <= 20.0_f32.max(med_h * 1.90) {
        return min_align;
    }
    f32::MAX
}

fn assign_cell_to_best_col(cell: &CellToken, cols: &[ColumnCluster], med_h: f32) -> usize {
    let mut best_col = 0;
    let mut best_dist = f32::MAX;
    for (c, col) in cols.iter().enumerate() {
        let cost = horizontal_match_cost(cell, col, med_h);
        let fallback = (cell.left() - col.avg_left())
            .abs()
            .min((cell.cx() - col.avg_center()).abs())
            .min((cell.right() - col.avg_right()).abs());
        let score = if cost < f32::MAX { cost } else { 10_000.0 + fallback };
        if score < best_dist {
            best_dist = score;
            best_col = c;
        }
    }
    best_col
}

pub fn reconstruct_from_tokens(raw_tokens: Vec<CellToken>) -> TableGrid {
    let mut tokens: Vec<CellToken> = Vec::with_capacity(raw_tokens.len());
    for t in raw_tokens {
        let cleaned = sanitize_tsv_cell(&t.text);
        if !cleaned.is_empty() && !is_pure_separator_noise_token(&cleaned) {
            tokens.push(CellToken {
                text: cleaned,
                x: t.x,
                y: t.y,
                w: t.w.max(1),
                h: if t.h > 0 { t.h } else { 16 },
            });
        }
    }

    if tokens.len() < MIN_TABLE_ROWS * MIN_TABLE_COLS {
        return TableGrid::default();
    }

    let mut heights: Vec<f32> = tokens.iter().map(|t| t.height()).collect();
    let mid = heights.len() / 2;
    heights.select_nth_unstable_by(mid, |a, b| a.total_cmp(b));
    let med_h = heights[mid].max(8.0);

    tokens.sort_by(|a, b| a.cy().total_cmp(&b.cy()));

    let mut rows: Vec<VisualRow> = Vec::new();
    for tok in tokens {
        let mut best_row: Option<usize> = None;
        let mut best_dy = f32::MAX;
        for (i, row) in rows.iter().enumerate().rev() {
            let ref_h = row.avg_h().min(tok.height()).max(8.0);
            let dy = (tok.cy() - row.avg_cy()).abs();
            if dy <= ref_h * 0.60 && dy < best_dy {
                best_dy = dy;
                best_row = Some(i);
            }
        }
        if let Some(idx) = best_row {
            rows[idx].sum_cy += tok.cy();
            rows[idx].sum_h += tok.height();
            rows[idx].cells.push(tok);
        } else {
            rows.push(VisualRow {
                sum_cy: tok.cy(),
                sum_h: tok.height(),
                cells: vec![tok],
            });
        }
    }

    if rows.len() < MIN_TABLE_ROWS {
        return TableGrid::default();
    }

    rows.sort_by(|a, b| a.avg_cy().total_cmp(&b.avg_cy()));

    let mut global_min_x = i32::MAX;
    let mut global_max_x = i32::MIN;
    for row in &mut rows {
        row.cells.sort_by(|a, b| a.left().total_cmp(&b.left()));
        let mut merged: Vec<CellToken> = Vec::with_capacity(row.cells.len());
        for c in row.cells.drain(..) {
            if let Some(prev) = merged.last_mut() {
                let gap = c.left() - prev.right();
                let local_h = ((prev.height() + c.height()) * 0.5).max(8.0);
                if gap < local_h * 0.95 {
                    prev.text.push(' ');
                    prev.text.push_str(&c.text);
                    let nx1 = prev.x.min(c.x);
                    let ny1 = prev.y.min(c.y);
                    let nx2 = (prev.x + prev.w).max(c.x + c.w);
                    let ny2 = (prev.y + prev.h).max(c.y + c.h);
                    prev.x = nx1;
                    prev.y = ny1;
                    prev.w = (nx2 - nx1).max(1);
                    prev.h = (ny2 - ny1).max(1);
                    continue;
                }
            }
            merged.push(c);
        }
        for cell in &merged {
            global_min_x = global_min_x.min(cell.x);
            global_max_x = global_max_x.max(cell.x + cell.w.max(1));
        }
        row.cells = merged;
    }

    // 1b. Cross-row 1D vertical whitespace corridor stitching
    if rows.len() >= 3 && global_max_x > global_min_x + 16 && (global_max_x - global_min_x) <= 16_384 {
        let span_w = (global_max_x - global_min_x + 4) as usize;
        let mut x_occ = vec![0u16; span_w];
        for r in &rows {
            let mut last_marked: i32 = -1;
            for cell in &r.cells {
                let x0 = (cell.x - global_min_x).clamp(0, span_w as i32 - 1);
                let x1 = (cell.x + cell.w.max(1) - global_min_x).clamp(x0, span_w as i32 - 1);
                let start_x = x0.max(last_marked + 1);
                for x in start_x..=x1 {
                    x_occ[x as usize] = x_occ[x as usize].saturating_add(1);
                }
                last_marked = last_marked.max(x1);
            }
        }
        let floor = (rows.len() / 4).max(2) as u16;
        for r in &mut rows {
            if r.cells.len() < 2 {
                continue;
            }
            let mut stitched: Vec<CellToken> = Vec::with_capacity(r.cells.len());
            for c in r.cells.drain(..) {
                if let Some(prev) = stitched.last_mut() {
                    let gap = c.left() - prev.right();
                    let local_h = ((prev.height() + c.height()) * 0.5).max(8.0);
                    if gap >= 0.0 && gap < local_h * 2.85 {
                        let gx0 = (prev.right().floor() as i32 - global_min_x).clamp(0, span_w as i32 - 1);
                        let gx1 = (c.left().ceil() as i32 - global_min_x).clamp(gx0, span_w as i32 - 1);
                        let mut min_occ = u16::MAX;
                        for x in gx0..=gx1 {
                            min_occ = min_occ.min(x_occ[x as usize]);
                        }
                        if min_occ != u16::MAX && min_occ >= floor {
                            prev.text.push(' ');
                            prev.text.push_str(&c.text);
                            let nx1 = prev.x.min(c.x);
                            let ny1 = prev.y.min(c.y);
                            let nx2 = (prev.x + prev.w).max(c.x + c.w);
                            let ny2 = (prev.y + prev.h).max(c.y + c.h);
                            prev.x = nx1;
                            prev.y = ny1;
                            prev.w = (nx2 - nx1).max(1);
                            prev.h = (ny2 - ny1).max(1);
                            continue;
                        }
                    }
                }
                stitched.push(c);
            }
            r.cells = stitched;
        }
    }

    let mut multi_col_rows = 0usize;
    let mut seed_row_idx = 0usize;
    let mut max_row_cols = 0usize;
    let mut col_hist = [0usize; 33];

    for (r, row) in rows.iter().enumerate() {
        let rc = row.cells.len();
        if rc >= MIN_TABLE_COLS {
            multi_col_rows += 1;
            if rc < col_hist.len() {
                col_hist[rc] += 1;
            }
            if rc > max_row_cols {
                max_row_cols = rc;
                seed_row_idx = r;
            }
        }
    }

    if multi_col_rows < MIN_MULTI_COL_ROWS || max_row_cols < MIN_TABLE_COLS {
        return TableGrid::default();
    }

    let mut stable_seed_cols = 0usize;
    let upper = max_row_cols.min(col_hist.len() - 1);
    for k in (MIN_TABLE_COLS..=upper).rev() {
        if col_hist[k] >= 2 {
            stable_seed_cols = k;
            break;
        }
    }
    if stable_seed_cols >= MIN_TABLE_COLS {
        for (r, row) in rows.iter().enumerate() {
            if row.cells.len() == stable_seed_cols {
                seed_row_idx = r;
                break;
            }
        }
    }

    let mut columns: Vec<ColumnCluster> = Vec::with_capacity(max_row_cols + 4);
    for cell in &rows[seed_row_idx].cells {
        let mut cc = ColumnCluster::new();
        cc.absorb(cell);
        columns.push(cc);
    }

    for (r, row) in rows.iter().enumerate() {
        if r == seed_row_idx || row.cells.len() < 2 {
            continue;
        }
        let mut used = vec![false; columns.len()];
        for cell in &row.cells {
            let mut best_col: Option<usize> = None;
            let mut best_cost = f32::MAX;
            for (c, col) in columns.iter().enumerate() {
                if used[c] {
                    continue;
                }
                let cost = horizontal_match_cost(cell, col, med_h);
                if cost < best_cost {
                    best_cost = cost;
                    best_col = Some(c);
                }
            }
            if let Some(c) = best_col {
                columns[c].absorb(cell);
                used[c] = true;
            } else if columns.len() < 32 {
                let mut new_col = ColumnCluster::new();
                new_col.absorb(cell);
                let cx = new_col.avg_center();
                let ins = columns.partition_point(|e| e.avg_center() < cx);
                columns.insert(ins, new_col);
                used.insert(ins, true);
            }
        }
    }

    columns.sort_by(|a, b| a.avg_center().total_cmp(&b.avg_center()));

    // 2b. Mutually exclusive overlapping column cluster merge
    let mut merged_any = true;
    while merged_any && columns.len() > MIN_TABLE_COLS {
        merged_any = false;
        for c in 0..(columns.len() - 1) {
            let left = columns[c];
            let right = columns[c + 1];
            let overlap = left.max_right.min(right.max_right) - left.min_left.max(right.min_left);
            let min_anchor_diff = (left.avg_left() - right.avg_left())
                .abs()
                .min((left.avg_center() - right.avg_center()).abs())
                .min((left.avg_right() - right.avg_right()).abs());
            let min_cnt = left.count.min(right.count);
            let max_cnt = left.count.max(right.count);
            let sparse_outlier = min_cnt <= (rows.len() / 5).max(1) && max_cnt >= 3;
            let related = overlap > -med_h * if sparse_outlier { 2.50 } else { 0.45 }
                || min_anchor_diff
                    <= (if sparse_outlier { 52.0_f32 } else { 24.0_f32 })
                        .max(med_h * if sparse_outlier { 4.60 } else { 2.15 });
            if !related {
                continue;
            }
            let mut cooccur = false;
            for r in &rows {
                let mut has_c = false;
                let mut has_next = false;
                for cell in &r.cells {
                    let assigned = assign_cell_to_best_col(cell, &columns, med_h);
                    if assigned == c {
                        has_c = true;
                    } else if assigned == c + 1 {
                        has_next = true;
                    }
                }
                if has_c && has_next {
                    cooccur = true;
                    break;
                }
            }
            if !cooccur {
                columns[c].merge_from(&right);
                columns.remove(c + 1);
                merged_any = true;
                break;
            }
        }
    }

    let stable_cols = columns.iter().filter(|col| col.count >= 2).count();
    if columns.len() < MIN_TABLE_COLS || stable_cols < MIN_TABLE_COLS {
        return TableGrid::default();
    }

    let num_rows = rows.len();
    let num_cols = columns.len();
    let mut grid = vec![vec![String::new(); num_cols]; num_rows];
    for (r, row) in rows.iter().enumerate() {
        for cell in &row.cells {
            let best_col = assign_cell_to_best_col(cell, &columns, med_h);
            if !grid[r][best_col].is_empty() {
                grid[r][best_col].push(' ');
            }
            grid[r][best_col].push_str(&cell.text);
        }
    }

    TableGrid {
        is_table: true,
        row_count: num_rows,
        col_count: num_cols,
        cells: grid,
    }
}
