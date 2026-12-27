//! Threads kept for splitting the pixels of one frame. Starting some for every surface costs
//! more than the surface.
use std::collections::VecDeque;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex, OnceLock};

/// How long a thread waits awake for more work before it sleeps.
const AWAKE: std::time::Duration = std::time::Duration::from_micros(300);

struct Task {
    /// Borrowed from `split`, which does not return before the last part is done.
    work: &'static (dyn Fn(usize) + Sync),
    parts: usize,
    next: AtomicUsize,
    done: AtomicUsize,
    failed: AtomicBool,
    owner: std::thread::Thread,
}
impl Task {
    /// Does parts until none is left to take.
    fn help(&self) {
        loop {
            let part = self.next.fetch_add(1, Ordering::Relaxed);
            if part >= self.parts {
                return;
            }
            if catch_unwind(AssertUnwindSafe(|| (self.work)(part))).is_err() {
                self.failed.store(true, Ordering::Relaxed);
            }
            if self.done.fetch_add(1, Ordering::AcqRel) + 1 == self.parts {
                self.owner.unpark();
            }
        }
    }
}
#[derive(Default)]
struct Crew {
    tasks: Mutex<VecDeque<Arc<Task>>>,
    wake: Condvar,
    /// Counts the tasks given out, for those who wait awake.
    given: AtomicUsize,
}
fn crew() -> &'static Crew {
    static CREW: OnceLock<&'static Crew> = OnceLock::new();
    CREW.get_or_init(|| {
        let crew: &'static Crew = Box::leak(Box::default());
        for _ in 1..hands() {
            // With fewer threads, or none, the caller does the rest.
            let _ = std::thread::Builder::new().name("mocida-paint".into()).spawn(move || loop {
                let mut tasks = crew.tasks.lock().unwrap_or_else(|e| e.into_inner());
                let task = loop {
                    if let Some(t) = tasks.front() {
                        break t.clone();
                    }
                    // The next surface of a frame comes within microseconds, sooner than a
                    // sleeping thread wakes.
                    let seen = crew.given.load(Ordering::Acquire);
                    drop(tasks);
                    let since = std::time::Instant::now();
                    while crew.given.load(Ordering::Acquire) == seen && since.elapsed() < AWAKE {
                        std::hint::spin_loop();
                    }
                    tasks = crew.tasks.lock().unwrap_or_else(|e| e.into_inner());
                    if tasks.is_empty() && crew.given.load(Ordering::Acquire) == seen {
                        tasks = crew.wake.wait(tasks).unwrap_or_else(|e| e.into_inner());
                    }
                };
                if task.next.load(Ordering::Relaxed) >= task.parts {
                    tasks.pop_front();
                    continue;
                }
                drop(tasks);
                task.help();
            });
        }
        crew
    })
}
/// How many threads may work at once, the caller among them.
pub(super) fn hands() -> usize {
    static HANDS: OnceLock<usize> = OnceLock::new();
    *HANDS.get_or_init(|| std::thread::available_parallelism().map_or(1, |n| n.get()).min(8))
}
/// Runs `work(0)` to `work(parts - 1)`, each once and at the same time where possible. Returns
/// when all are done.
pub(super) fn split(parts: usize, work: &(dyn Fn(usize) + Sync)) {
    if parts < 2 || hands() < 2 {
        return (0..parts).for_each(work);
    }
    // SAFETY: `work` is only called for a part below `parts`, and this waits for all of them.
    let work = unsafe { std::mem::transmute::<&(dyn Fn(usize) + Sync), &'static (dyn Fn(usize) + Sync)>(work) };
    let task = Arc::new(Task {
        work,
        parts,
        next: AtomicUsize::new(0),
        done: AtomicUsize::new(0),
        failed: AtomicBool::new(false),
        owner: std::thread::current(),
    });
    let crew = crew();
    {
        let mut tasks = crew.tasks.lock().unwrap_or_else(|e| e.into_inner());
        tasks.push_back(task.clone());
        crew.given.fetch_add(1, Ordering::Release);
    }
    crew.wake.notify_all();
    task.help();
    let mut turns = 0;
    while task.done.load(Ordering::Acquire) < parts {
        turns += 1;
        if turns < 2000 {
            std::hint::spin_loop();
        } else {
            std::thread::park();
        }
    }
    crew.tasks.lock().unwrap_or_else(|e| e.into_inner()).retain(|t| !Arc::ptr_eq(t, &task));
    assert!(!task.failed.load(Ordering::Relaxed), "a part of the frame failed");
}
/// Lets the parts of `split` write to places of one slice that never overlap.
pub(super) struct Shared<T>(*mut T, usize);
unsafe impl<T: Send> Sync for Shared<T> {}
impl<T> Shared<T> {
    pub(super) fn new(all: &mut [T]) -> Self {
        Self(all.as_mut_ptr(), all.len())
    }
    /// # Safety
    /// No other part may use any of these places at the same time, and the slice must outlive it.
    #[allow(clippy::mut_from_ref)]
    pub(super) unsafe fn range(&self, from: usize, to: usize) -> &mut [T] {
        assert!(from <= to && to <= self.1);
        unsafe { std::slice::from_raw_parts_mut(self.0.add(from), to - from) }
    }
}

#[test]
fn every_part_runs_once_and_a_panic_comes_back() {
    for parts in [0, 1, 2, 7, 64] {
        let runs: Vec<AtomicUsize> = (0..parts).map(|_| AtomicUsize::new(0)).collect();
        split(parts, &|k| {
            // A part may split its own work.
            split(3, &|_| {
                runs[k].fetch_add(1, Ordering::Relaxed);
            });
        });
        assert!(runs.iter().all(|n| n.load(Ordering::Relaxed) == 3));
    }
    let failed = catch_unwind(|| split(8, &|k| assert_ne!(k, 5)));
    assert!(failed.is_err());
    split(8, &|_| {});
}
