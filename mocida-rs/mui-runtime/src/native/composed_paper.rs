//! The sheet of a Scroll that the browser scrolls by itself: a frame beside the frame.
use super::*;

/// The sheet kept with a frame.
#[derive(Default)]
pub(super) struct Paper {
    sheet: Option<Box<Frame>>,
    /// Number, area, offset, end of travel, top, height and margin of the sheet on show.
    place: Option<[f32; 10]>,
    /// The tick of the sheet the browser holds.
    sent: u64,
    /// On a sheet: scenes are lifted even in a frame drawn at once.
    at_once: bool,
}

impl Frame {
    pub(in crate::native::composed) fn take_sheet(&mut self) -> Box<Frame> {
        self.paper.sheet.take().unwrap_or_else(|| {
            let mut sheet = Box::<Frame>::default();
            sheet.send_runs();
            sheet
        })
    }
    pub(in crate::native::composed) fn give_sheet(&mut self, sheet: Box<Frame>) {
        self.paper.sheet = Some(sheet);
    }
    pub(in crate::native::composed) fn drop_sheet(&mut self) {
        if self.paper.sheet.is_some() {
            self.paper = Paper::default();
        }
    }
    pub(in crate::native::composed) fn sheet_differs(&self) -> bool {
        self.paper.sheet.as_ref().is_some_and(|s| s.differs())
    }
    pub(in crate::native::composed) fn lifts_at_once(&mut self) {
        self.paper.at_once = true;
    }
    pub(super) fn lifted_at_once(&self) -> bool {
        self.paper.at_once
    }
    /// Puts the sheet in its place and moves its labels into the coordinates of the content.
    pub(in crate::native::composed) fn place_sheet(&mut self, place: [f32; 10]) {
        let top = place[7];
        let whole = Rect::new(0., 0., place[3], place[8]);
        let end = (place[6] + place[4]).ceil().max(top + place[8]);
        for l in &mut self.labels {
            l.y += top;
            if let Some((r, c, _)) = &mut l.layout {
                r.y += top;
                // The edge of the sheet cuts nothing that the browser does not cut itself.
                if *c == whole {
                    *c = Rect::new(0., 0., whole.w, end);
                } else {
                    c.y += top;
                }
            }
        }
        self.paper.place = Some(place);
    }
    /// Writes the sheet of this frame, if it has one.
    pub(super) fn write_sheet(&mut self, out: &mut Vec<u8>) {
        use std::io::Write;
        let sent = self.paper.sent;
        let Some(sheet) = self.paper.sheet.as_mut() else { return };
        let Some(place) = sheet.paper.place else { return };
        out.extend_from_slice(b",\"sheet\":{\"at\":");
        let _ = serde_json::to_writer(&mut *out, &place);
        let _ = write!(out, ",\"width\":{},\"height\":{},\"pixels\":{},\"tick\":{},\"dirty\":",
            sheet.width, sheet.height, sheet.pixels.as_ptr() as usize, sheet.tick);
        let fresh = sheet.tick != sent;
        if fresh {
            let _ = serde_json::to_writer(&mut *out, &sheet.dirty_cells());
        } else {
            out.extend_from_slice(b"[]");
        }
        out.extend_from_slice(b",\"shift\":");
        let _ = serde_json::to_writer(&mut *out, &sheet.shift_cells().filter(|_| fresh));
        out.extend_from_slice(b",\"labels\":");
        match &mut sheet.held {
            Some(held) if !fresh || alike_rows(held, &sheet.labels) => out.extend_from_slice(b"null"),
            Some(held) => {
                write_rows(out, held, &sheet.labels);
                held.clone_from(&sheet.labels);
            }
            None => out.extend_from_slice(b"null"),
        }
        out.push(b'}');
        self.paper.sent = sheet.tick;
    }
}
