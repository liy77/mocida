//! Hidden probe or production launch with no SDL fallback and no file poller.
//! Build against the standalone mocida_native archive; see NATIVE_UI.md.
use mui_runtime::native::{self, Options, Outcome};
use std::path::PathBuf;
use std::process::ExitCode;

#[cfg(all(windows, not(mui_native_plain)))]
#[path = "C:\\Users\\hcsbr\\Versailles\\windows\\host\\voice.rs"]
mod versailles_voice;
#[cfg(all(windows, not(mui_native_plain)))]
#[path = "C:\\Users\\hcsbr\\Versailles\\windows\\host\\providers.rs"]
mod versailles_providers;
#[cfg(all(windows, not(mui_native_plain)))]
#[path = "C:\\Users\\hcsbr\\Versailles\\windows\\host\\demo.rs"]
mod versailles_demo;

#[cfg(windows)]
#[path = "shell.rs"]
mod shell;
#[cfg(windows)]
#[path = "packaged.rs"]
mod packaged;

const USAGE: &str = "usage: mui-native [--native-probe] <file.mui>";

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("mui-native: {message}");
            ExitCode::FAILURE
        }
    }
}

/// The document to open: the one this program carries, or a file.
struct Subject {
    path: PathBuf,
    source: Option<String>,
    sidecar: Option<String>,
}

fn run() -> Result<(), String> {
    #[cfg(windows)]
    if let Some(app) = packaged::app() {
        packaged::keep_log(&app);
        return open(Subject { path: app.path, source: Some(app.source), sidecar: app.sidecar }, false);
    }
    let mut path = None;
    let mut probe = false;
    for arg in std::env::args_os().skip(1) {
        if arg == "--native-probe" {
            probe = true;
        } else if arg == "--help" || arg == "-h" {
            println!("{USAGE}\nExperimental desktop host, no SDL fallback.");
            return Ok(());
        } else if path.is_some() || arg.to_string_lossy().starts_with('-') {
            return Err(USAGE.into());
        } else {
            path = Some(PathBuf::from(arg));
        }
    }
    open(Subject { path: path.ok_or(USAGE)?, source: None, sidecar: None }, probe)
}

fn open(subject: Subject, probe: bool) -> Result<(), String> {
    let path = subject.path;
    if path.with_file_name("app.bundle").is_file() {
        return Err("app.bundle requires the full host".into());
    }
    for key in [
        "MOCIDA_SCRIPT",
        "MOCIDA_CONTROL",
        "MOCIDA_WINDOW_DISPLAY",
        "MOCIDA_WINDOW_MINIMIZED",
        "MOCIDAD_BENCH_SCREEN",
    ] {
        if std::env::var_os(key).is_some() {
            return Err(format!("{key} requires the full host"));
        }
    }
    let carried = subject.source.is_some();
    let source = match subject.source {
        Some(source) => source,
        None => std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?,
    };
    mui_runtime::validate_source(&source)?;
    let doc = mui_syntax::parse(&source);
    let entry = mui_runtime::entry_view(&doc).ok_or("missing entry view")?;
    let cfg = mui_runtime::window_config(&doc, &entry.name);
    native::set_canvas_painter("lagoonGrid", |p| {
        let (w, h) = (p.width(), p.height());
        for j in 0..9 {
            let y = h * 0.5 + (j as f32 - 4.) * 34.;
            let len = if j % 4 == 0 { 16. } else { 7. };
            if !p.fill_rect(28., y, len, 1., 0x8ec4d899)
                || !p.fill_rect(w - 28. - len, y, len, 1., 0x8ec4d899)
            {
                return false;
            }
        }
        let blur = p.signal("blur").unwrap_or_default().clamp(0, 24);
        for i in 0..=24 {
            let x = w - 174. + i as f32 * 6.;
            let size = if i % 6 == 0 { 12. } else { 6. };
            let color = if i <= blur { 0x81f3d6ff } else { 0x63859dff };
            if !p.fill_rect(x, h - 32. - size, 2., size, color) {
                return false;
            }
        }
        p.fill_circle(w - 174. + blur as f32 * 6., h - 24., 3., 0x81f3d6ff)
    });
    native::set_canvas_painter("studioMeter", |p| {
        let w = p.width();
        let yaw = p.signal("heading").unwrap_or_default() as f32;
        let x = w * 0.5 + yaw * (w - 48.) / 60.;
        if !p.fill_rect(0., 0., w, 76., 0x182638ff)
            || !p.line((24., 44.), (w - 24., 44.), 2., 0x68819cff)
        {
            return false;
        }
        for i in 0..=30 {
            let h = if i % 5 == 0 { 12. } else { 5. };
            if !p.fill_rect(23. + i as f32 * (w - 48.) / 30., 44. - h, 2., h, 0x99b1caff) {
                return false;
            }
        }
        p.fill_circle(x, 44., 6., 0x4be2bdff)
            && p.fill_polygon(&[(x - 5., 58.), (x + 5., 58.), (x, 52.)], 0x4be2bdff)
            && p.draw_text("AZIMUTE", "Segoe UI", 12., 22., 7., 0xc7d6ebff)
    });
    let mut ready = |name: &str| eprintln!("mui-native: ui-backend={name}");
    #[cfg(all(windows, not(mui_native_plain)))]
    let is_versailles = path
        .file_name()
        .and_then(|n| n.to_str())
        .is_some_and(|n| {
            let n = n.to_ascii_lowercase();
            n.contains("versailles") || n.contains("moonfall")
        });
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut voice_host = versailles_voice::VoiceHost::default();
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut provider_host = versailles_providers::ProviderHost::default();
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut demo_host = versailles_demo::DemoHost::default();
    #[cfg(all(windows, not(mui_native_plain)))]
    let hosted = is_versailles && !probe;
    #[cfg(all(windows, not(mui_native_plain)))]
    let mut hosts = |b: &mut native::SignalBridge<'_>| {
        if hosted {
            voice_host.tick(b);
            provider_host.tick(b);
            demo_host.tick(b);
        }
    };
    #[cfg(any(not(windows), mui_native_plain))]
    let hosted = false;
    #[cfg(any(not(windows), mui_native_plain))]
    let mut hosts = |_: &mut native::SignalBridge<'_>| {};
    let mut sidecar = match subject.sidecar {
        _ if probe => None,
        // A packaged app never takes commands from a file beside it.
        None if carried => None,
        Some(text) => sidecar::Sidecar::read(&path, &text),
        None => sidecar::Sidecar::load(&path),
    };
    let has_sidecar = sidecar.is_some();
    #[cfg(windows)]
    if sidecar.as_ref().is_some_and(|s| s.tray().is_some()) {
        if !shell::claim(&path, &cfg.title) {
            return Ok(());
        }
    }
    let mut tick_fn = |b: &mut native::SignalBridge<'_>| {
        hosts(b);
        if let Some(s) = sidecar.as_mut() {
            #[cfg(windows)]
            if let Some(tip) = s.tray() {
                shell::attach(&cfg.title, tip, &path.with_file_name("assets").join("icons").join("app.ico"));
            }
            s.tick(b);
        }
    };
    // The poll timer is what lets sidecar output reach the UI between input events.
    let mut poll_fn = || false;
    let options = Options {
        base_dir: path.parent(),
        seed: None,
        hidden: std::env::var("MOCIDA_WINDOW_HIDDEN").as_deref() == Ok("1"),
        probe,
        on_ready: Some(&mut ready),
        on_poll: if has_sidecar { Some(&mut poll_fn) } else { None },
        on_tick: if hosted || has_sidecar {
            Some(&mut tick_fn)
        } else {
            None
        },
    };
    // SAFETY: run() is invoked once, synchronously, from main().
    match unsafe { native::try_run(&doc, &cfg, options) }? {
        Outcome::Closed { events, .. } => {
            if probe {
                eprintln!("mui-native: native-probe ok events={events}");
            }
            Ok(())
        }
        Outcome::Unsupported(reason) => Err(format!("native UI unavailable: {reason}")),
        Outcome::Reload(_) => Err("unexpected reload request".into()),
    }
}

/// Background commands next to the UI. `<stem>.sidecar` holds lines like
/// `go_wa: mikasa run --services wa_qr.mika` or `go_wall(wall_src, wall_blur): ...`.
/// `go_wa!: ...` also starts the command once at launch.
/// `sel@(sel, wa_slot): ...` is resident: it starts at launch and stays up; every
/// change of the signal or an input writes `name=value` lines for all of them,
/// then an empty line, to its stdin (no new process, so answers are immediate).
/// A change of the signal starts the command (replacing a previous run) in the UI
/// folder with `MUI_DATA` set to its `.data` folder and each listed input as
/// `MUI_<NAME>`. Its stdout lines `SET name value` become signal updates;
/// `SWAP name old new` is a `SET` that only counts while the signal still is `old`.
/// `save: theme, wall_path, t_*` keeps those signals (a trailing `*` matches a
/// prefix) in `.data/<stem>.saved`, restored at launch before any job runs.
mod sidecar {
    use mui_runtime::native::SignalBridge;
    use std::collections::BTreeMap;
    use std::io::{BufRead, BufReader, Write};
    use std::path::{Path, PathBuf};
    use std::process::{Child, ChildStdin, Command, Stdio};
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::mpsc::{channel, Receiver, Sender};
    use std::time::{Duration, Instant};

    struct Job {
        signal: String,
        inputs: Vec<String>,
        program: String,
        args: Vec<String>,
        autostart: bool,
        resident: bool,
        seen: Option<String>,
        sent_values: Vec<String>,
        run: u64,
        child: Option<Child>,
        stdin: Option<ChildStdin>,
        failures: u32,
        started: Option<Instant>,
        retry_at: Option<Instant>,
    }

    /// Signals (or notifications, with an empty name) one job set together.
    type Line = (usize, u64, Vec<(String, String)>);

    /// Stands where a signal's name would be; no signal has a space in its name.
    const SWAP: &str = "SWAP ";

    /// A wake-up is already on its way to the window.
    static WAKING: AtomicBool = AtomicBool::new(false);

    /// Hands what a job set to the window and wakes it, so an answer shows in the
    /// next frame instead of waiting for the poll timer. False once the window is gone.
    fn deliver(tx: &Sender<Line>, line: Line) -> bool {
        if tx.send(line).is_err() {
            return false;
        }
        if !WAKING.swap(true, Ordering::AcqRel) {
            mui_runtime::native::request_poll();
        }
        true
    }

    pub struct Sidecar {
        dir: PathBuf,
        jobs: Vec<Job>,
        tx: Sender<Line>,
        rx: Receiver<Line>,
        save: Vec<String>,
        store: PathBuf,
        tray: Option<String>,
        restored: bool,
        saved: BTreeMap<String, String>,
        /// The signals `save` matches, and how many signals there were when they were listed.
        kept: (usize, Vec<String>),
    }

    fn wanted(patterns: &[String], name: &str) -> bool {
        patterns.iter().any(|p| match p.strip_suffix('*') {
            Some(prefix) => name.starts_with(prefix),
            None => p == name,
        })
    }

    fn escape(v: &str) -> String {
        v.replace('\\', "\\\\").replace('\n', "\\n").replace('\r', "\\r")
    }

    fn unescape(v: &str) -> String {
        let mut out = String::with_capacity(v.len());
        let mut chars = v.chars();
        while let Some(c) = chars.next() {
            if c != '\\' {
                out.push(c);
                continue;
            }
            match chars.next() {
                Some('n') => out.push('\n'),
                Some('r') => out.push('\r'),
                Some(other) => out.push(other),
                None => {}
            }
        }
        out
    }

    impl Sidecar {
        pub fn load(ui: &Path) -> Option<Self> {
            Self::read(ui, &std::fs::read_to_string(ui.with_extension("sidecar")).ok()?)
        }

        pub fn read(ui: &Path, text: &str) -> Option<Self> {
            let parent = ui.parent().filter(|p| !p.as_os_str().is_empty());
            let dir = parent.unwrap_or(Path::new(".")).canonicalize().ok()?;
            // Child tools and the image loader expect a plain drive path, not \\?\C:\...
            let plain = dir.to_str().and_then(|d| d.strip_prefix(r"\\?\")).map(PathBuf::from);
            let dir = plain.unwrap_or(dir);
            let mut jobs = Vec::new();
            let mut save = Vec::new();
            let mut tray = None;
            for line in text.lines().map(str::trim) {
                if line.is_empty() || line.starts_with('#') {
                    continue;
                }
                let Some((head, command)) = line.split_once(':') else {
                    continue;
                };
                let head = head.trim();
                if head == "tray" {
                    tray = Some(command.trim().to_owned());
                    continue;
                }
                if head == "save" {
                    save.extend(command.split(',').map(|v| v.trim().to_owned()).filter(|v| !v.is_empty()));
                    continue;
                }
                let (head, resident) = match head.split_once('(') {
                    Some((name, rest)) if name.trim_end().ends_with('@') => {
                        (format!("{}({rest}", name.trim_end().trim_end_matches('@')), true)
                    }
                    None if head.ends_with('@') => (head.trim_end_matches('@').to_owned(), true),
                    _ => (head.to_owned(), false),
                };
                let head = head.as_str();
                let (head, autostart) = match head.split_once('(') {
                    Some((name, rest)) if name.trim_end().ends_with('!') => {
                        (format!("{}({rest}", name.trim_end().trim_end_matches('!')), true)
                    }
                    None if head.ends_with('!') => (head.trim_end_matches('!').to_owned(), true),
                    _ => (head.to_owned(), false),
                };
                let (signal, inputs) = match head.split_once('(') {
                    Some((name, rest)) => (
                        name.trim(),
                        rest.trim_end_matches(')')
                            .split(',')
                            .map(|v| v.trim().to_owned())
                            .filter(|v| !v.is_empty())
                            .collect(),
                    ),
                    None => (head.trim(), Vec::new()),
                };
                let mut words = command.split_whitespace().map(str::to_owned);
                let Some(mut program) = words.next() else {
                    continue;
                };
                // A program in the app's own folder, whatever folder the app was started from.
                if program.contains('/') && dir.join(&program).is_file() {
                    program = dir.join(&program).components().collect::<PathBuf>().to_string_lossy().into_owned();
                }
                jobs.push(Job {
                    signal: signal.to_owned(),
                    inputs,
                    program,
                    args: words.collect(),
                    autostart,
                    resident,
                    seen: None,
                    sent_values: Vec::new(),
                    run: 0,
                    child: None,
                    stdin: None,
                    failures: 0,
                    started: None,
                    retry_at: None,
                });
            }
            if jobs.is_empty() && save.is_empty() && tray.is_none() {
                return None;
            }
            let stem = ui.file_stem().and_then(|s| s.to_str()).unwrap_or("ui");
            let store = dir.join(".data").join(format!("{stem}.saved"));
            let (tx, rx) = channel();
            Some(Self { dir, jobs, tx, rx, save, store, tray, restored: false, saved: BTreeMap::new(), kept: (0, Vec::new()) })
        }

        pub fn tray(&self) -> Option<&str> {
            self.tray.as_deref()
        }

        /// Seeds the saved signals once, before any job sees its first value.
        fn restore(&mut self, b: &mut SignalBridge<'_>) {
            self.restored = true;
            let Ok(text) = std::fs::read_to_string(&self.store) else {
                return;
            };
            for line in text.lines() {
                if let Some((name, value)) = line.split_once('=') {
                    if wanted(&self.save, name) {
                        let value = unescape(value);
                        b.set(name, value.clone());
                        self.saved.insert(name.to_owned(), value);
                    }
                }
            }
        }

        fn persist(&mut self, b: &SignalBridge<'_>) {
            // Runs after every event: only the saved signals are looked at, and only
            // a change copies them.
            if self.kept.0 != b.count() {
                let mut names = b.names();
                self.kept.0 = names.len();
                names.retain(|n| wanted(&self.save, n));
                names.sort_unstable(); // Same order as the saved BTreeMap.
                self.kept.1 = names;
            }
            let same = self.kept.1.len() == self.saved.len()
                && self.kept.1.iter().zip(&self.saved).all(|(n, (key, old))| {
                    n == key && old == b.get(n).unwrap_or("")
                });
            if same {
                return;
            }
            let now: BTreeMap<String, String> =
                self.kept.1.iter().map(|n| (n.clone(), b.get(n).unwrap_or("").to_owned())).collect();
            let text: String = now.iter().map(|(k, v)| format!("{k}={}\n", escape(v))).collect();
            let _ = std::fs::create_dir_all(self.dir.join(".data"));
            let tmp = self.store.with_extension("saved.tmp");
            if std::fs::write(&tmp, text).is_ok() && std::fs::rename(&tmp, &self.store).is_ok() {
                self.saved = now;
            }
        }

        pub fn tick(&mut self, b: &mut SignalBridge<'_>) {
            if !self.restored {
                self.restore(b);
            }
            // Cleared before reading: a line that comes later asks for a tick of its own.
            WAKING.store(false, Ordering::Release);
            for (index, job) in self.jobs.iter_mut().enumerate() {
                if job.resident {
                    feed(&self.dir, &self.tx, index, job, b);
                    continue;
                }
                let now = b.get(&job.signal).unwrap_or("");
                // The first value is the baseline; only later changes start a run,
                // unless the line is marked `name!` to run once at launch too.
                let changed = match &job.seen {
                    Some(seen) => seen != now,
                    None => job.autostart,
                };
                if job.seen.as_deref() != Some(now) {
                    job.seen = Some(now.to_owned());
                }
                if changed {
                    job.failures = 0;
                    job.retry_at = None;
                    start(&self.dir, &self.tx, index, job, b);
                } else if job.autostart && revive_due(job) {
                    start(&self.dir, &self.tx, index, job, b);
                }
            }
            while let Ok((index, run, lines)) = self.rx.try_recv() {
                if self.jobs[index].run != run {
                    continue;
                }
                for (name, value) in lines {
                    if name.is_empty() {
                        // A notification, silenced by the app's own `notify` switches.
                        let off = |n: &str| b.get(n) == Some("0");
                        if !off("notify") && !off("notify_wa") {
                            #[cfg(windows)]
                            {
                                let (title, body) = value.split_once('\t').unwrap_or((value.as_str(), ""));
                                super::shell::notify(title, body);
                            }
                        }
                    } else if name == SWAP {
                        let mut words = value.splitn(3, ' ');
                        if let (Some(name), Some(old), Some(new)) = (words.next(), words.next(), words.next()) {
                            if b.get(name) == Some(old) {
                                b.set(name, new.to_owned());
                            }
                        }
                    } else {
                        b.set(&name, value);
                    }
                }
            }
            if !self.save.is_empty() {
                self.persist(b);
            }
        }
    }

    impl Drop for Sidecar {
        fn drop(&mut self) {
            for job in &mut self.jobs {
                stop(job);
            }
        }
    }

    /// Resident jobs: (re)start when not running, then send the inputs whenever they change.
    fn feed(dir: &Path, tx: &Sender<Line>, index: usize, job: &mut Job, b: &SignalBridge<'_>) {
        let names = std::iter::once(&job.signal).chain(job.inputs.iter().filter(|i| **i != job.signal));
        // A scroll can tick hundreds of times without changing a resident
        // job's inputs. Compare the original strings before building its wire batch.
        let values = names.clone().map(|name| b.get(name).unwrap_or(""));
        if values.clone().eq(job.sent_values.iter().map(String::as_str)) {
            return;
        }
        let mut now = String::new();
        for name in names {
            now.push_str(name);
            now.push('=');
            now.push_str(&escape(b.get(name).unwrap_or("")));
            now.push('\n');
        }
        now.push('\n');
        let sent_values: Vec<String> = values.map(str::to_owned).collect();
        let exited = match job.child.as_mut() {
            Some(child) => !matches!(child.try_wait(), Ok(None)),
            None => true,
        };
        // A job that died is started again on the next change, never in a loop.
        if exited {
            start(dir, tx, index, job, b);
        }
        let sent = job.stdin.as_mut().is_some_and(|s| s.write_all(now.as_bytes()).and_then(|_| s.flush()).is_ok());
        if sent {
            job.sent_values = sent_values;
        } else {
            stop(job);
        }
    }

    /// A `name!` job is a service the app depends on (a chat connection): when it
    /// dies with an error it is started again: at once when it had been working for a while,
    /// and waiting longer after each run that fails right away.
    fn revive_due(job: &mut Job) -> bool {
        if let Some(Ok(Some(status))) = job.child.as_mut().map(|child| child.try_wait()) {
            job.child = None;
            if !status.success() {
                let ran = job.started.map_or(Duration::ZERO, |at| at.elapsed());
                let (wait, failures) = revive_wait(ran, job.failures);
                eprintln!("mui-native: {} stopped ({status}) after {} s; again in {} s", job.signal, ran.as_secs(), wait.as_secs());
                job.failures = failures;
                job.retry_at = Some(Instant::now() + wait);
            }
        }
        let due = job.retry_at.is_some_and(|at| Instant::now() >= at);
        if due {
            job.retry_at = None;
        }
        due
    }

    /// How long a job that died after `ran` waits, and its failures in a row from then on.
    fn revive_wait(ran: Duration, failures: u32) -> (Duration, u32) {
        if ran >= Duration::from_secs(20) {
            return (Duration::ZERO, 0);
        }
        (Duration::from_secs(2 << failures.min(5)), failures + 1)
    }

    fn stop(job: &mut Job) {
        job.stdin = None;
        if let Some(mut child) = job.child.take() {
            let _ = child.kill();
            let _ = child.wait();
        }
    }

    fn start(dir: &Path, tx: &Sender<Line>, index: usize, job: &mut Job, b: &SignalBridge<'_>) {
        stop(job);
        job.run += 1;
        let data = dir.join(".data");
        let _ = std::fs::create_dir_all(&data);
        let log = std::fs::File::create(data.join(format!("{}.log", job.signal)))
            .map(Stdio::from)
            .unwrap_or_else(|_| Stdio::null());
        let mut command = Command::new(&job.program);
        command
            .args(&job.args)
            .current_dir(dir)
            .env("MUI_DATA", &data)
            .env("MUI_SIGNAL", &job.signal)
            .stdin(if job.resident { Stdio::piped() } else { Stdio::null() })
            .stdout(Stdio::piped())
            .stderr(log);
        for input in &job.inputs {
            command.env(format!("MUI_{}", input.to_ascii_uppercase()), b.get(input).unwrap_or(""));
        }
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            const CREATE_NO_WINDOW: u32 = 0x0800_0000;
            command.creation_flags(CREATE_NO_WINDOW);
        }
        let mut child = match command.spawn() {
            Ok(child) => child,
            Err(e) => {
                eprintln!("mui-native: sidecar {}: {e}", job.program);
                return;
            }
        };
        #[cfg(windows)]
        reaper::adopt(&child);
        job.started = Some(Instant::now());
        job.stdin = child.stdin.take();
        if let Some(out) = child.stdout.take() {
            let (tx, run) = (tx.clone(), job.run);
            std::thread::spawn(move || {
                // Between `BEGIN` and `COMMIT` the lines are held and applied in one frame, so a
                // screen never shows half of an answer; `DROP` (or a new `BEGIN`) forgets them.
                let mut held: Option<Vec<(String, String)>> = None;
                for line in BufReader::new(out).lines().map_while(Result::ok) {
                    match line.trim_end() {
                        "BEGIN" => {
                            held = Some(Vec::new());
                            continue;
                        }
                        "DROP" => {
                            held = None;
                            continue;
                        }
                        "COMMIT" => {
                            if held.take().is_some_and(|lines| !deliver(&tx, (index, run, lines))) {
                                break;
                            }
                            continue;
                        }
                        _ => {}
                    }
                    // `COPY text` puts the text on the clipboard; U+2028 stands for a line break.
                    #[cfg(windows)]
                    if let Some(text) = line.strip_prefix("COPY ") {
                        super::shell::copy(&text.replace('\u{2028}', "\r\n"));
                        continue;
                    }
                    // An empty signal name carries a notification.
                    let (name, value) = if let Some(note) = line.strip_prefix("NOTIFY ") {
                        ("", note)
                    } else if let Some(rest) = line.strip_prefix("SET ") {
                        rest.split_once(' ').unwrap_or((rest, ""))
                    } else if line.starts_with("SWAP ") {
                        // `SWAP name old new` sets a signal only while it still is `old`, so a
                        // job never undoes what was picked while it worked.
                        (SWAP, &line[5..])
                    } else {
                        continue;
                    };
                    let pair = (name.to_owned(), value.trim_end().to_owned());
                    if let Some(lines) = held.as_mut() {
                        lines.push(pair);
                    } else if !deliver(&tx, (index, run, vec![pair])) {
                        break;
                    }
                }
            });
        }
        job.child = Some(child);
    }

    /// Windows does not end children with their parent. Each job joins one Job
    /// object that is never closed by hand, so the system ends the whole tree
    /// (including the `guest.exe` that `mikasa run` starts) when the window exits.
    #[cfg(windows)]
    mod reaper {
        use std::ffi::c_void;
        use std::os::windows::io::AsRawHandle;
        use std::sync::OnceLock;

        #[repr(C)]
        struct BasicLimit {
            per_process_time: i64,
            per_job_time: i64,
            flags: u32,
            min_working_set: usize,
            max_working_set: usize,
            active_processes: u32,
            affinity: usize,
            priority_class: u32,
            scheduling_class: u32,
        }

        #[repr(C)]
        struct ExtendedLimit {
            basic: BasicLimit,
            io: [u64; 6],
            process_memory: usize,
            job_memory: usize,
            peak_process_memory: usize,
            peak_job_memory: usize,
        }

        extern "system" {
            fn CreateJobObjectW(attributes: *mut c_void, name: *const u16) -> *mut c_void;
            fn SetInformationJobObject(job: *mut c_void, class: i32, info: *const c_void, len: u32) -> i32;
            fn AssignProcessToJobObject(job: *mut c_void, process: *mut c_void) -> i32;
        }

        const EXTENDED_LIMIT_INFORMATION: i32 = 9;
        const KILL_ON_JOB_CLOSE: u32 = 0x2000;

        fn job() -> usize {
            static JOB: OnceLock<usize> = OnceLock::new();
            *JOB.get_or_init(|| unsafe {
                let job = CreateJobObjectW(std::ptr::null_mut(), std::ptr::null());
                if job.is_null() {
                    return 0;
                }
                let mut info: ExtendedLimit = std::mem::zeroed();
                info.basic.flags = KILL_ON_JOB_CLOSE;
                let len = std::mem::size_of::<ExtendedLimit>() as u32;
                SetInformationJobObject(job, EXTENDED_LIMIT_INFORMATION, (&info as *const ExtendedLimit).cast(), len);
                job as usize
            })
        }

        pub fn adopt(child: &std::process::Child) {
            let job = job();
            if job != 0 {
                unsafe { AssignProcessToJobObject(job as *mut c_void, child.as_raw_handle() as *mut c_void) };
            }
        }
    }
}
