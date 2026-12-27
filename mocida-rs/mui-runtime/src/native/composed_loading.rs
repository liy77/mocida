//! Pictures read and decoded beside the drawing: a frame never waits for a photo. A picture that
//! is not here yet is asked for, drawn as nothing, and taken by the frame after it arrives.
use super::{reduce, Loaded, Picture};
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    sync::{Condvar, Mutex, OnceLock},
};

/// Files up to this size are decoded in the frame that needs them, while it has time.
pub(in crate::native::composed) const SMALL_FILE: u64 = 32 * 1024;
/// Milliseconds a frame spends on them.
pub(in crate::native::composed) const FRAME_SHARE: f32 = 3.;

enum Job {
    /// Waiting or being read, for a place of this many pixels.
    Asked((usize, usize)),
    Ready(Result<Loaded, String>),
}

#[derive(Default)]
struct Desk {
    jobs: HashMap<PathBuf, Job>,
    /// The last one asked for is the first one read: it is what the user looks at.
    waiting: Vec<PathBuf>,
}

struct Loader {
    desk: Mutex<Desk>,
    more: Condvar,
}

fn loader() -> &'static Loader {
    static LOADER: OnceLock<Loader> = OnceLock::new();
    static STARTED: OnceLock<()> = OnceLock::new();
    let loader = LOADER.get_or_init(|| Loader { desk: Mutex::default(), more: Condvar::new() });
    STARTED.get_or_init(|| {
        let hands = std::thread::available_parallelism().map_or(1, |n| n.get() / 4).clamp(1, 4);
        for _ in 0..hands {
            // Without a thread the desk is served by `take`.
            let _ = std::thread::Builder::new().name("pictures".into()).spawn(|| serve(loader));
        }
    });
    loader
}

fn serve(loader: &'static Loader) {
    loop {
        let (path, place) = {
            let Ok(mut desk) = loader.desk.lock() else { return };
            loop {
                if let Some(path) = desk.waiting.pop() {
                    if let Some(Job::Asked(place)) = desk.jobs.get(&path) {
                        break (path, *place);
                    }
                    continue;
                }
                desk = match loader.more.wait(desk) {
                    Ok(desk) => desk,
                    Err(_) => return,
                };
            }
        };
        // A decoder that panics on a broken file must not take the thread with it.
        let read = std::panic::catch_unwind(|| Loaded::read_for(&path, place).map(|p| p.near(place)))
            .unwrap_or_else(|_| Err(format!("unsupported picture: {}", path.display())));
        let Ok(mut desk) = loader.desk.lock() else { return };
        desk.jobs.insert(path, Job::Ready(read));
    }
}

/// The picture of a file once it was read, or its error; None while it is on its way.
/// `place` is the size in pixels it will be shown at.
pub(in crate::native::composed) fn take(path: &Path, place: (usize, usize)) -> Option<Result<Picture, String>> {
    let loader = loader();
    let mut desk = loader.desk.lock().ok()?;
    match desk.jobs.get(path) {
        Some(Job::Ready(_)) => match desk.jobs.remove(path) {
            Some(Job::Ready(read)) => Some(read.map(Picture::from)),
            _ => None,
        },
        Some(Job::Asked(_)) => None,
        None => {
            desk.jobs.insert(path.to_path_buf(), Job::Asked(place));
            desk.waiting.push(path.to_path_buf());
            drop(desk);
            loader.more.notify_one();
            None
        }
    }
}

impl Loaded {
    /// Prepares what the first frame with the picture needs, so that it does not count millions of pixels.
    fn near(mut self, place: (usize, usize)) -> Self {
        self.solid = Some(self.pixels.iter().all(|p| p >> 24 == 255));
        let (w, h) = (place.0 * 2, place.1 * 2);
        // The frames of a moving one all have the size of the first.
        if w == 0 || h == 0 || self.reel.is_some() {
            return self;
        }
        // Covers the place whatever its shape. The rest of a photo would only cost memory: a larger
        // place reads the file again.
        let k = (w as f32 / self.width as f32).max(h as f32 / self.height as f32);
        if k < 0.8 {
            let size = (((self.width as f32 * k).ceil() as usize).max(1), ((self.height as f32 * k).ceil() as usize).max(1));
            self.pixels = reduce(&self.pixels, self.width, self.height, size.0, size.1);
            (self.width, self.height) = size;
            self.reduced = true;
        }
        self
    }
}

#[cfg(test)]
mod tests {
    use super::super::{Frame, Reel, Sprite};
    use super::*;
    use crate::native::composed::Rect;
    use std::rc::Rc;

    fn file(name: &str, bytes: &[u8]) -> PathBuf {
        let path = std::env::temp_dir().join(format!("mui-loading-{name}-{}", std::process::id()));
        std::fs::write(&path, bytes).unwrap();
        path
    }
    fn png(side: u32) -> Vec<u8> {
        let mut out = Vec::new();
        let mut png = png::Encoder::new(&mut out, side, side);
        png.set_color(png::ColorType::Rgb);
        png.set_depth(png::BitDepth::Eight);
        let pixels: Vec<u8> = (0..side * side).flat_map(|i| [i as u8, (i >> 8) as u8, 90]).collect();
        png.write_header().unwrap().write_image_data(&pixels).unwrap();
        out
    }
    fn wait(path: &Path, place: (usize, usize)) -> Result<Picture, String> {
        for _ in 0..2000 {
            if let Some(read) = take(path, place) {
                return read;
            }
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
        panic!("the picture never came");
    }

    #[test]
    fn a_picture_is_read_beside_the_frame_and_looks_the_same() {
        let path = file("same.png", &png(400));
        assert!(take(&path, (40, 40)).is_none(), "the first frame does not wait");
        let beside = wait(&path, (40, 40)).unwrap();
        let now = Picture::decode(&path).unwrap();
        assert_eq!((beside.size(), now.size()), ((80., 80.), (400., 400.)));
        assert!(beside.solid() && now.solid());
        // A larger place asks for the file again; the small one is within rounding of a direct reduction.
        assert!(beside.too_small((81, 81)) && !beside.too_small((80, 80)) && !now.too_small((900, 900)));
        let far = beside.at(40, 40).iter().zip(now.at(40, 40).iter()).any(|(a, b)| {
            (0..4).any(|k| ((a >> (k * 8)) & 255).abs_diff((b >> (k * 8)) & 255) > 2)
        });
        assert!(!far);
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn a_broken_file_is_an_error_and_the_next_one_still_comes() {
        let bad = file("bad.png", b"\x89PNG not a picture");
        let good = file("good.png", &png(20));
        assert!(wait(&bad, (10, 10)).is_err());
        assert_eq!(wait(&good, (10, 10)).unwrap().size(), (20., 20.));
        for path in [bad, good] {
            std::fs::remove_file(path).unwrap();
        }
    }

    /// Plays the clip named by `MOCIDA_TEST_CLIP`; there is none in the repository.
    #[cfg(windows)]
    #[test]
    fn a_clip_plays_as_a_picture() {
        let Some(path) = std::env::var_os("MOCIDA_TEST_CLIP").map(PathBuf::from) else { return };
        let start = std::time::Instant::now();
        let picture = wait(&path, (144, 96)).unwrap();
        println!("first picture {:?} after {:?}", picture.size(), start.elapsed());
        assert!(picture.moves() && picture.size().0.max(picture.size().1) <= 256.);
        for _ in 0..2000 {
            if picture.reel.as_ref().unwrap().lock().unwrap().done {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
        let reel = picture.reel.as_ref().unwrap().lock().unwrap();
        println!("{} pictures, {} ms, after {:?}", reel.frames.len(), reel.total, start.elapsed());
        assert!(reel.done && reel.frames.len() > 1);
        assert!(reel.frames.iter().any(|f| f.0 != reel.frames[0].0), "it moves");
        if let Some(out) = std::env::var_os("MOCIDA_TEST_CLIP_OUT") {
            let mut ppm = format!("P6 {} {} 255\n", picture.width, picture.height).into_bytes();
            ppm.extend(reel.frames[reel.frames.len() / 2].0.iter().flat_map(|p| [(p >> 16) as u8, (p >> 8) as u8, *p as u8]));
            std::fs::write(out, ppm).unwrap();
        }
    }

    #[test]
    fn the_size_of_a_clip_is_read_from_its_header() {
        let part = |name: &[u8], body: &[u8]| [&(body.len() as u32 + 8).to_be_bytes()[..], name, body].concat();
        let track = |turned: bool, w: u32, h: u32| {
            let matrix = if turned { [0, 65536, 0, 0, 0, 0, 0, 0, 1 << 30] } else { [65536, 0, 0, 0, 65536, 0, 0, 0, 1 << 30] };
            let tail: Vec<u8> = matrix.into_iter().chain([w << 16, h << 16]).flat_map(u32::to_be_bytes).collect();
            part(b"trak", &part(b"tkhd", &[vec![0; 40], tail].concat()))
        };
        for (turned, size) in [(false, (200., 356.)), (true, (356., 200.))] {
            let moov = part(b"moov", &[track(false, 0, 0), track(turned, 200, 356)].concat());
            let clip = [part(b"ftyp", b"mp42\0\0\0\0mp42"), part(b"mdat", &[7; 50]), moov].concat();
            let path = file(if turned { "turned.mp4" } else { "clip.mp4" }, &clip);
            assert_eq!(Picture::measure(&path), Some(size));
            std::fs::write(&path, &clip[..clip.len() - 9]).unwrap();
            assert_eq!(Picture::measure(&path), None, "cut short");
            std::fs::remove_file(path).unwrap();
        }
    }

    #[test]
    fn a_reel_plays_what_it_has_and_never_skips_ahead_of_the_decoder() {
        let mut reel = Reel::default();
        reel.add(vec![1], 40);
        assert_eq!((reel.step(1000), reel.step(1039), reel.step(1500)), (0, 0, 0));
        // The second frame arrived late: it is the next one, not one of the past.
        reel.add(vec![2], 40);
        assert_eq!((reel.step(1501), reel.step(1540)), (1, 1));
        reel.done = true;
        let seen: Vec<usize> = (0..4).map(|i| reel.step(1545 + i * 40)).collect();
        assert_eq!(seen, [0, 1, 0, 1]);
    }

    #[cfg(windows)]
    #[test]
    fn a_moving_picture_keeps_the_corners_of_its_message_and_a_pill_behind_its_note() {
        let mut reel = Reel { done: true, from: Some(super::super::clock_ms()), ..Reel::default() };
        reel.add(vec![0xffffffff; 64], 3_600_000);
        let reel = std::sync::Arc::new(Mutex::new(reel));
        let picture = Rc::new(Picture { reel: Some(reel), ..Picture::from_pixels(vec![0xffffffff; 64], 8, 8) });
        let mut frame = Frame { width: 100, height: 80, scale: 1., pixels: vec![0xff000000; 8000], ..Frame::default() };
        let r = Rect::new(10., 10., 80., 60.);
        frame.push_mask(r, 20.);
        frame.sprite(r, r, &picture, 1.);
        frame.tag(&picture, Rect::new(40., 50., 40., 16.), 0x73000000);
        frame.masks.pop();
        let seen = super::super::shown::of(&frame);
        let at = |x: usize, y: usize| seen[y * 100 + x] & 0xff;
        assert_eq!((at(11, 11), at(88, 68), at(50, 12), at(50, 30)), (0, 0, 255, 255));
        assert!((130..150).contains(&at(60, 58)), "45% black over white: {}", at(60, 58));
        // The same once something lies over it and it became part of the pixels.
        frame.flush();
        frame.settle(Rect::new(20., 20., 4., 4.));
        assert_eq!((frame.sprites.len(), frame.sunk.len()), (0, 1));
        let at = |x: usize, y: usize| frame.pixels[y * 100 + x] & 0xff;
        assert_eq!((at(50, 30), at(11, 11)), (255, 0));
        assert!((130..150).contains(&at(60, 58)), "{}", at(60, 58));
    }

    #[test]
    fn a_paint_is_asked_for_only_when_a_moving_picture_changes() {
        let mut reel = Reel { done: true, from: Some(super::super::clock_ms()), ..Reel::default() };
        reel.add(vec![1], 3_600_000);
        reel.add(vec![2], 3_600_000);
        let reel = std::sync::Arc::new(Mutex::new(reel));
        let picture = Rc::new(Picture { reel: Some(reel.clone()), ..Picture::from_pixels(vec![1], 1, 1) });
        let r = Rect::new(0., 0., 1., 1.);
        let mut frame = Frame::default();
        frame.sprites.push(Sprite { r, clip: r, picture: picture.clone(), opacity: 1., round: None, tag: None });
        picture.with_frame(|_, _, _| ());
        assert_eq!(frame.sprites_due(), 0);
        reel.lock().unwrap().frames[0].1 = 0;
        assert_eq!(frame.sprites_due(), 1);
        // Under something else it is part of the pixels, so the frame is made again.
        let sprite = frame.sprites.remove(0);
        frame.sunk.push(sprite.picture);
        assert!(frame.has_sprites());
        assert_eq!(frame.sprites_due(), 2);
    }
}
